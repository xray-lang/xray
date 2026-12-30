/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_net_tls_checked.c - Verify the declared operations of the net library through Checked transport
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

/* Nothing but the declaration itself can carry the number of an operation. */
static void reject_forged(const XrXirModule *module, uint32_t index) {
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
    XrXirFunctionIdentity *identity = &identities[index];
    XrXirFunction *function = &functions[index];

    identity->promises ^= XR_XIR_FUNCTION_NO_SUSPEND;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_STRUCTURE);
    *identity = module->declarations->functions[index];
    identity->exported = true;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_STRUCTURE);
    *identity = module->declarations->functions[index];
    CHECK(identity->module != declarations.root_module);
    identity->module = declarations.root_module;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
    *identity = module->declarations->functions[index];

    function->name_length--;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
    *function = module->functions[index];
    function->error_type = XR_XIR_STRING;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
    *function = module->functions[index];
    function->result = xr_xir_type_is_nullable(module->types, function->result) ?
        xr_xir_nullable_element(module->types, function->result) : XR_XIR_F64;
    CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
    *function = module->functions[index];
    if (function->parameter_count) {
        function->parameter_count--;
        CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
        *function = module->functions[index];
    }
    for (uint32_t i = 0; i < function->parameter_count; ++i) {
        XrXirType parameters[XR_NATIVE_ENTRY_PARAMETERS];
        memcpy(parameters, function->parameters, function->parameter_count * sizeof(*parameters));
        parameters[i] = XR_XIR_F64;
        function->parameters = parameters;
        CHECK(xir_native_callable_verify(&forged, index) == XR_XIR_BAD_TYPE);
        *function = module->functions[index];
    }
    xr_free(identities);
    xr_free(functions);
}

static const char NET_MODULE[] = "stdlib-module-v1:module=3:net:path=10:net/net.xr";

static bool function_named(const XrXirFunction *function, const char *name) {
    return function->name && function->name_length == strlen(name) && !memcmp(function->name, name, strlen(name));
}

static void verify_checked(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    CHECK(module && module->declarations);
    XrXirEffects *effects = NULL;
    CHECK(xr_xir_compile_effects_analyze(artifact, &effects) == XR_XIR_OK);
    unsigned declared = 0, waiting = 0;
    uint32_t wrapper = UINT32_MAX;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunctionIdentity *identity = &module->declarations->functions[i];
        if (identity->exported && function_named(&module->functions[i], "handshake")) wrapper = i;
        const XrNativeEntry *entry = xr_native_entry(identity->native_callable);
        if (!entry || strcmp(entry->module, NET_MODULE)) continue;
        const bool suspends = entry->flags & XR_NATIVE_ENTRY_SUSPENDS;
        CHECK(xir_native_callable_verify(module, i) == XR_XIR_OK);
        XrXirEffectFacts facts = xr_xir_effects_read(effects, i);
        CHECK(facts.status == XR_XIR_OK && module->functions[i].error_type == XR_XIR_NEVER &&
            facts.control.suspend == (suspends ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_NONE));
        reject_forged(module, i);
        ++declared;
        waiting += suspends;
    }
    CHECK(waiting && declared > waiting);
    /* The exported function waits because the method it calls reaches the declaration. */
    CHECK(wrapper != UINT32_MAX);
    XrXirEffectFacts caller = xr_xir_effects_read(effects, wrapper);
    CHECK(caller.status == XR_XIR_OK && caller.control.suspend == XR_XIR_EFFECT_MAY &&
        caller.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL);
    XrXirEffectFacts method = xr_xir_effects_read(effects, caller.suspend_witness.callee);
    CHECK(method.status == XR_XIR_OK && method.control.suspend == XR_XIR_EFFECT_MAY &&
        method.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL);
    const XrNativeEntry *reached = xr_native_entry(
        module->declarations->functions[method.suspend_witness.callee].native_callable);
    CHECK(reached && !strcmp(reached->module, NET_MODULE) && !strcmp(reached->name, "__tlsHandshake"));
    xr_xir_compile_effects_free(effects);
}

static void write_checked(XrXirCompileContext *context, const char *project, const char *entry,
    const char *stdlib, const char *packet_path) {
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context->resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_PROJECT, "net-tls-checked", project};
    XrXirSourceRequest request = {.session = session, .entry_path = entry, .authority = &authority,
        .context = context, .stdlib_path = stdlib, .linkage_kind = XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check(&request, &source, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "%d:%d: %s\n", diagnostic.line, diagnostic.column, diagnostic.message);
    CHECK(status == XR_XIR_OK && source.checked);
    verify_checked(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    FILE *file = fopen(packet_path, "wb");
    CHECK(file);
    CHECK(fwrite(packet.bytes, 1, packet.length, file) == packet.length);
    CHECK(fclose(file) == 0);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
}

static void read_checked(XrXirCompileContext *context, const char *packet_path) {
    FILE *file = fopen(packet_path, "rb");
    CHECK(file && fseek(file, 0, SEEK_END) == 0);
    long size = ftell(file);
    CHECK(size > 0 && fseek(file, 0, SEEK_SET) == 0);
    size_t length = (size_t)size;
    uint8_t *bytes = xr_malloc(length);
    CHECK(bytes && fread(bytes, 1, length, file) == length);
    CHECK(fclose(file) == 0);
    XrXirArtifact *decoded = NULL;
    CHECK(xr_xir_compile_checked_read(context, bytes, length, &decoded, NULL) == XR_XIR_OK);
    memset(bytes, 0xa5, length);
    xr_free(bytes);
    verify_checked(decoded);
    xr_xir_compile_artifact_free(decoded);
}

int main(int argc, char **argv) {
    CHECK((argc == 6 && strcmp(argv[1], "write") == 0) || (argc == 3 && strcmp(argv[1], "read") == 0));
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {0};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    context.limits = xr_xir_compile_default_limits();
    if (argc == 6)
        write_checked(&context, argv[2], argv[3], argv[4], argv[5]);
    else
        read_checked(&context, argv[2]);
    xr_compile_resources_release(context.resources);
    return 0;
}
