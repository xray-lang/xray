/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_net_tls_checked.c - Verify native Net provenance through Checked transport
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

static void reject_forged_leaf(const XrXirModule *module, uint32_t leaf, const char *wrong_name) {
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

    identities[leaf].promises ^= XR_XIR_FUNCTION_NO_SUSPEND;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf] = module->declarations->functions[leaf];
    identities[leaf].exported = true;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf].exported = false;
    CHECK(identities[leaf].module != declarations.root_module);
    identities[leaf].module = declarations.root_module;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    identities[leaf] = module->declarations->functions[leaf];

    functions[leaf].name = wrong_name;
    functions[leaf].name_length = (uint32_t)strlen(wrong_name);
    CHECK(xir_native_callable_verify(&forged, leaf) == XR_XIR_BAD_TYPE);
    functions[leaf] = module->functions[leaf];
    XrXirType parameters[5];
    uint32_t parameter_count = functions[leaf].parameter_count;
    CHECK(parameter_count >= 1 && parameter_count <= 5);
    memcpy(parameters, functions[leaf].parameters, parameter_count * sizeof(*parameters));
    const uint32_t last = parameter_count - 1;
    parameters[last] = parameters[last] == XR_XIR_STRING ? XR_XIR_I64 : XR_XIR_STRING;
    functions[leaf].parameters = parameters;
    CHECK(xir_native_callable_verify(&forged, leaf) != XR_XIR_OK);
    if (identities[leaf].native_callable == XR_NATIVE_CALLABLE_NET_READ_INTO) {
        memcpy(parameters, module->functions[leaf].parameters, parameter_count * sizeof(*parameters));
        parameters[1] = xr_xir_cell_element(module->types, parameters[1]);
        CHECK(xir_native_callable_verify(&forged, leaf) == XR_XIR_BAD_TYPE);
    }
    if (xir_net_tls_context_create(identities[leaf].native_callable)) {
        functions[leaf] = module->functions[leaf];
        functions[leaf].result = xr_xir_nullable_element(module->types, functions[leaf].result);
        CHECK(xir_native_callable_verify(&forged, leaf) == XR_XIR_BAD_TYPE);
    } else if (xir_net_tls_context_handshake(identities[leaf].native_callable)) {
        memcpy(parameters, module->functions[leaf].parameters, parameter_count * sizeof(*parameters));
        parameters[0] = parameters[1];
        CHECK(xir_native_callable_verify(&forged, leaf) == XR_XIR_BAD_TYPE);
    }
    xr_free(identities);
    xr_free(functions);
}

static void verify_checked(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    CHECK(module && module->declarations);
    uint32_t leaf = UINT32_MAX, wrapper = UINT32_MAX;
    uint32_t stream_read = UINT32_MAX, read_into = UINT32_MAX, protocol = UINT32_MAX;
    uint32_t tcp_write = UINT32_MAX, stream_write = UINT32_MAX;
    XrXirEffects *effects = NULL;
    CHECK(xr_xir_compile_effects_analyze(artifact, &effects) == XR_XIR_OK);
    unsigned context_leaves = 0;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunctionIdentity *identity = &module->declarations->functions[i];
        const XrXirFunction *function = &module->functions[i];
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE) {
            CHECK(leaf == UINT32_MAX);
            leaf = i;
        }
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED) {
            CHECK(stream_read == UINT32_MAX);
            stream_read = i;
        }
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_READ_INTO) {
            CHECK(read_into == UINT32_MAX);
            read_into = i;
        }
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL) {
            CHECK(protocol == UINT32_MAX);
            protocol = i;
        }
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_TCP_WRITE) {
            CHECK(tcp_write == UINT32_MAX);
            tcp_write = i;
        }
        if (identity->native_callable == XR_NATIVE_CALLABLE_NET_STREAM_WRITE) {
            CHECK(stream_write == UINT32_MAX);
            stream_write = i;
        }
        if (xir_net_tls_context_create(identity->native_callable) || xir_net_tls_context_handshake(identity->native_callable)) {
            const bool factory = xir_net_tls_context_create(identity->native_callable);
            CHECK(xir_native_callable_verify(module, i) == XR_XIR_OK);
            CHECK(function->error_type == XR_XIR_NEVER);
            CHECK(((identity->promises & XR_XIR_FUNCTION_NO_SUSPEND) != 0) == factory);
            XrXirEffectFacts facts = xr_xir_effects_read(effects, i);
            CHECK(facts.status == XR_XIR_OK && facts.control.throws == XR_XIR_EFFECT_NONE &&
                facts.control.suspend == (factory ? XR_XIR_EFFECT_NONE : XR_XIR_EFFECT_MAY));
            XrXirType storage = factory ? xr_xir_nullable_element(module->types, function->result) : function->parameters[0];
            CHECK(xir_native_nominal_identity(module->types, storage, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE));
            CHECK(factory || xir_net_wrapper(module->types, function->parameters[1], false, false));
            reject_forged_leaf(module, i, "__foreignTlsContext");
            context_leaves |= 1u << (identity->native_callable - XR_NATIVE_CALLABLE_NET_TLS_CLIENT_CONTEXT);
        }
        const char name[] = "handshake";
        if (identity->exported && function->name_length == sizeof(name) - 1 &&
            !memcmp(function->name, name, sizeof(name) - 1)) wrapper = i;
    }
    CHECK(context_leaves == 15);
    CHECK(leaf != UINT32_MAX && wrapper != UINT32_MAX && stream_read != UINT32_MAX && read_into != UINT32_MAX &&
        protocol != UINT32_MAX && tcp_write != UINT32_MAX && stream_write != UINT32_MAX);
    CHECK(xir_native_callable_verify(module, leaf) == XR_XIR_OK);
    const XrXirFunction *function = &module->functions[leaf];
    CHECK(function->parameter_count == 4 && function->result == XR_XIR_I64 && function->error_type == XR_XIR_NEVER);
    CHECK(xir_net_wrapper(module->types, function->parameters[0], false, false));
    CHECK(function->parameters[1] == XR_XIR_STRING && function->parameters[2] == XR_XIR_I64 &&
        xr_xir_array_element(module->types, function->parameters[3]) == XR_XIR_U8);
    const XrXirFunction *stream_function = &module->functions[stream_read];
    CHECK(xir_native_callable_verify(module, stream_read) == XR_XIR_OK);
    CHECK(stream_function->parameter_count == 3 && stream_function->error_type == XR_XIR_NEVER &&
        stream_function->parameters[1] == XR_XIR_I64 && stream_function->parameters[2] == XR_XIR_I64 &&
        xir_net_wrapper(module->types, stream_function->parameters[0], false, false) &&
        xr_xir_array_element(module->types, xr_xir_nullable_element(module->types, stream_function->result)) == XR_XIR_U8);
    XrXirEffectFacts native = xr_xir_effects_read(effects, leaf);
    XrXirEffectFacts caller = xr_xir_effects_read(effects, wrapper);
    CHECK(native.status == XR_XIR_OK && native.control.suspend == XR_XIR_EFFECT_MAY &&
        native.control.throws == XR_XIR_EFFECT_NONE);
    CHECK(caller.status == XR_XIR_OK && caller.control.suspend == XR_XIR_EFFECT_MAY &&
        caller.suspend_witness.cause == XR_XIR_EFFECT_CAUSE_CALL && caller.suspend_witness.callee == leaf);
    XrXirEffectFacts read = xr_xir_effects_read(effects, stream_read);
    CHECK(read.status == XR_XIR_OK && read.control.suspend == XR_XIR_EFFECT_MAY &&
        read.control.throws == XR_XIR_EFFECT_NONE);
    const XrXirFunction *into_function = &module->functions[read_into];
    CHECK(xir_native_callable_verify(module, read_into) == XR_XIR_OK && into_function->parameter_count == 3 &&
        into_function->result == XR_XIR_I64 && into_function->error_type == XR_XIR_NEVER &&
        xir_net_wrapper(module->types, into_function->parameters[0], false, false) &&
        xr_xir_type_is_cell(module->types, into_function->parameters[1]) &&
        xr_xir_array_element(module->types, xr_xir_cell_element(module->types, into_function->parameters[1])) == XR_XIR_U8 &&
        into_function->parameters[2] == XR_XIR_I64);
    XrXirEffectFacts into = xr_xir_effects_read(effects, read_into);
    CHECK(into.status == XR_XIR_OK && into.control.suspend == XR_XIR_EFFECT_MAY &&
        into.control.throws == XR_XIR_EFFECT_NONE);
    const XrXirFunction *protocol_function = &module->functions[protocol];
    CHECK(xir_native_callable_verify(module, protocol) == XR_XIR_OK && protocol_function->parameter_count == 1 &&
        xir_net_wrapper(module->types, protocol_function->parameters[0], false, false) &&
        xr_xir_type_is_nullable(module->types, protocol_function->result) &&
        xr_xir_nullable_element(module->types, protocol_function->result) == XR_XIR_STRING);
    XrXirEffectFacts selected = xr_xir_effects_read(effects, protocol);
    CHECK(selected.status == XR_XIR_OK && selected.control.suspend == XR_XIR_EFFECT_NONE &&
        selected.control.throws == XR_XIR_EFFECT_NONE);
    const uint32_t writers[] = {tcp_write, stream_write};
    for (unsigned i = 0; i < sizeof(writers) / sizeof(writers[0]); ++i) {
        uint32_t id = writers[i];
        const XrXirFunction *writer = &module->functions[id];
        CHECK(xir_native_callable_verify(module, id) == XR_XIR_OK);
        CHECK(writer->parameter_count == 2 && writer->result == XR_XIR_I64 && writer->error_type == XR_XIR_NEVER &&
            xir_net_wrapper(module->types, writer->parameters[0], false, false) &&
            xr_xir_array_element(module->types, writer->parameters[1]) == XR_XIR_U8);
        XrXirEffectFacts write = xr_xir_effects_read(effects, id);
        CHECK(write.status == XR_XIR_OK && write.control.suspend == XR_XIR_EFFECT_MAY &&
            write.control.throws == XR_XIR_EFFECT_NONE);
    }
    xr_xir_compile_effects_free(effects);
    reject_forged_leaf(module, leaf, "handshake");
    reject_forged_leaf(module, stream_read, "__streamReadOwnex");
    reject_forged_leaf(module, read_into, "__readIntx");
    reject_forged_leaf(module, protocol, "__tlsNegotiatedProtocox");
    reject_forged_leaf(module, tcp_write, "__tcpWritx");
    reject_forged_leaf(module, stream_write, "__writeBytex");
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
