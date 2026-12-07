/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_net_tls_checked.c - Verify TLS handshake provenance through Checked transport
 */
#include "base/xmalloc.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_effects.h"
#include "xir/xxir_native_callable.h"
#include "xir/xxir_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); exit(1); } } while (0)

static void reject_forged_leaf(const XrXirModule *module, uint32_t leaf) {
    size_t count = module->function_count;
    XrXirFunctionIdentity *identities = xr_malloc(count * sizeof(*identities));
    XrXirFunction *functions = xr_malloc(count * sizeof(*functions));
    CHECK(identities && functions);
    memcpy(identities, module->declarations->functions, count * sizeof(*identities));
    memcpy(functions, module->functions, count * sizeof(*functions));
    XrXirDeclarations declarations = *module->declarations;
    declarations.functions = identities;
    XrXirModule forged = *module;
    forged.declarations = &declarations;
    forged.functions = functions;

    identities[leaf].promises = XR_XIR_FUNCTION_NO_SUSPEND;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf].promises = 0;
    identities[leaf].exported = true;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf].exported = false;
    CHECK(identities[leaf].module != declarations.root_module);
    identities[leaf].module = declarations.root_module;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf] = module->declarations->functions[leaf];

    functions[leaf].name = "handshake";
    functions[leaf].name_length = (uint32_t)strlen(functions[leaf].name);
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    functions[leaf] = module->functions[leaf];
    XrXirType parameters[4];
    memcpy(parameters, functions[leaf].parameters, sizeof(parameters));
    parameters[3] = XR_XIR_STRING;
    functions[leaf].parameters = parameters;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    xr_free(identities);
    xr_free(functions);
}

static void verify_checked(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    CHECK(module && module->declarations);
    uint32_t leaf = UINT32_MAX, wrapper = UINT32_MAX;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunctionIdentity *identity = &module->declarations->functions[i];
        const XrXirFunction *function = &module->functions[i];
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE) {
            CHECK(leaf == UINT32_MAX);
            leaf = i;
        }
        const char name[] = "handshake";
        if (identity->exported && function->name_length == sizeof(name) - 1 &&
            !memcmp(function->name, name, sizeof(name) - 1)) wrapper = i;
    }
    CHECK(leaf != UINT32_MAX && wrapper != UINT32_MAX);
    CHECK(xir_native_callable_verify(module, leaf) == XR_XIR_OK);
    const XrXirFunction *function = &module->functions[leaf];
    CHECK(function->parameter_count == 4 && function->result == XR_XIR_I64 && function->error_type == XR_XIR_NEVER);
    CHECK(xir_net_wrapper(module->types, function->parameters[0], false));
    CHECK(function->parameters[1] == XR_XIR_STRING && function->parameters[2] == XR_XIR_I64 &&
        xr_xir_array_element(module->types, function->parameters[3]) == XR_XIR_U8);

    XrXirEffects *effects = NULL;
    CHECK(xr_xir_compile_effects_analyze(artifact, &effects) == XR_XIR_OK);
    XrXirEffectFacts native = xr_xir_effects_read(effects, leaf);
    XrXirEffectFacts caller = xr_xir_effects_read(effects, wrapper);
    CHECK(native.status == XR_XIR_OK && native.control.suspend == XR_XIR_EFFECT_MAY &&
        native.control.throws == XR_XIR_EFFECT_NONE);
    CHECK(caller.status == XR_XIR_OK && caller.control.suspend == XR_XIR_EFFECT_MAY &&
        caller.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL && caller.suspend_witness.callee == leaf);
    xr_xir_compile_effects_free(effects);
    reject_forged_leaf(module, leaf);
}

int main(int argc, char **argv) {
    CHECK(argc == 4);
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {0};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    context.limits = xr_xir_compile_default_limits();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_PROJECT, "net-tls-checked", argv[1]};
    XrXirSourceRequest request = {.session = session, .entry_path = argv[2], .authority = &authority,
        .context = &context, .stdlib_path = argv[3], .linkage_kind = XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check(&request, &source, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "%d:%d: %s\n", diagnostic.line, diagnostic.column, diagnostic.message);
    CHECK(status == XR_XIR_OK && source.checked);
    verify_checked(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
    XrXirArtifact *decoded = NULL;
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    memset(packet.bytes, 0xa5, packet.length);
    xr_xir_compile_checked_packet_free(&packet);
    verify_checked(decoded);
    xr_xir_compile_artifact_free(decoded);
    xr_compile_resources_release(context.resources);
    return 0;
}
