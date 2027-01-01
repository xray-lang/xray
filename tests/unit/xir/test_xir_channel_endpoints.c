/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * Direction is an admitted type fact at construction and at every channel use.
 */
#include "base/xresource_limits.h"
#include "base/xsha256.h"
#include "shared/xnative_declaration.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_constraint_proof.h"
#include "xir/xxir_construction_internal.h"
#include "types/xty_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xir/xxir_internal.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void seal(XrXirCheckedPacket *packet) {
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    xr_sha256_update(&hash, packet->bytes, 32);
    xr_sha256_update(&hash, packet->bytes + 64, packet->length - 64);
    xr_sha256_final(&hash, packet->bytes + 32);
}

static void cold(const XrXirCompileContext *context, XrXirArtifact *checked) {
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    XrXirArtifact *read = NULL;
    CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &read, NULL) == XR_XIR_OK);
    const XrXirTypes *types = xr_xir_compile_artifact_module(read)->types;
    CHECK(types && types->count == 4 && types->nodes[0].kind == XR_XIR_TYPE_SENDER &&
          types->nodes[1].kind == XR_XIR_TYPE_RECEIVER);
    xr_xir_compile_artifact_free(read);
    read = NULL;
    CHECK(packet.length > 64 && packet.bytes[12] == XR_XIR_CHECKED_CONTRACT);
    --packet.bytes[12];
    seal(&packet);
    CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &read, NULL) == XR_XIR_BAD_STRUCTURE && !read);
    ++packet.bytes[12];

    /* Search for the full pair of serialized type rows (kind, span, element)
     * to forge a legacy single handle under the current, valid packet digest. */
    const uint8_t prefix[24] = {XR_XIR_TYPE_SENDER,0,0,0,0,0,0,0,XR_XIR_I64,0,0,0,
                                XR_XIR_TYPE_RECEIVER,0,0,0,0,0,0,0,XR_XIR_I64,0,0,0};
    size_t found = 0;
    for (size_t i = 64; i + sizeof(prefix) <= packet.length; ++i) {
        if (!memcmp(packet.bytes + i, prefix, sizeof(prefix))) {
            CHECK(!found);
            found = i;
        }
    }
    CHECK(found != 0);
    packet.bytes[found] = XR_XIR_TYPE_CHANNEL;
    seal(&packet);
    CHECK(xr_xir_compile_checked_read(context, packet.bytes, packet.length, &read, NULL) == XR_XIR_BAD_TYPE && !read);
    xr_xir_compile_checked_packet_free(&packet);
}

static const char prelude[] = "stdlib-module-v1:module=7:prelude:path=27:prelude/builtin_symbols.def";

/* The answer to a send, as the prelude declares it. */
static const XrXirNominalTable *send_result(void) {
    static const XrXirConstraint unbound = {0};
    static const XrXirNominalField value = {.name={"value",5}, .type=(XrXirType)XR_XIR_TYPE_PARAMETER_BASE};
    static const XrXirNominalVariant variants[] = {{.name={"Sent",4}},
        {.name={"Closed",6}, .field_begin=0, .field_count=1}};
    static XrXirNominalDeclaration declaration = {.module={prelude,sizeof(prelude)-1}, .name={"SendResult",10},
        .exported=1, .constraints=&unbound, .parameter_count=1, .fields=&value, .field_count=1,
        .kind=XR_XIR_NOMINAL_ENUM, .variants=variants, .variant_count=2,
        .native={.native_id=XR_NATIVE_DECLARATION_SEND_RESULT}};
    static const XrXirNominalTable table = {.declarations=&declaration, .count=1};
    memcpy(declaration.native.source_fingerprint,
        xr_native_declaration_by_id(XR_NATIVE_DECLARATION_SEND_RESULT)->source_fingerprint.bytes,
        sizeof(declaration.native.source_fingerprint));
    return &table;
}

typedef enum EndpointCase { CORRECT, OLD_HANDLE, REVERSED, MIXED_PAYLOAD, SEND_ON_RX, RECV_ON_TX, SINGLE_NEW } EndpointCase;

static void verify_case(const XrXirCompileContext *context, EndpointCase variant) {
    const XrXirType tx = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    const XrXirType rx = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + 1);
    const XrXirType pair = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + 2);
    const XrXirType answer = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + 3);
    XrXirCallableParameter fields[] = {{.type=tx}, {.type=rx}};
    XrXirType message = XR_XIR_I64;
    XrXirTypeNode nodes[] = {{.kind=XR_XIR_TYPE_SENDER,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_RECEIVER,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_TUPLE,.parameters=fields,.parameter_count=2},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=0,.arguments=&message,.argument_count=1}}};
    XrXirTypes types = {.nodes=nodes,.count=4,.nominals=send_result()};
    uint32_t operands[] = {2,0,3,0};
    XrXirInstruction ops[] = {
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_CHANNEL_NEW,.type=pair,.args={0}},
        {.op=XR_XIR_TUPLE_FIELD,.type=tx,.args={1}},
        {.op=XR_XIR_TUPLE_FIELD,.type=rx,.args={1},.immediate=1},
        {.op=XR_XIR_CHANNEL_SEND,.type=answer,.args={0,2}},
        {.op=XR_XIR_CHANNEL_RECV_OR,.type=XR_XIR_I64,.args={2,2}},
        {.op=XR_XIR_CHANNEL_CLOSE,.args={2}},
        {.op=XR_XIR_CHANNEL_IS_CLOSED,.type=XR_XIR_BOOL,.args={3}},
        {.op=XR_XIR_RETURN,.args={5}}
    };
    switch (variant) {
        case OLD_HANDLE: nodes[0].kind=XR_XIR_TYPE_CHANNEL; break;
        case REVERSED: fields[0].type=rx; fields[1].type=tx; break;
        case MIXED_PAYLOAD: nodes[1].element=XR_XIR_STRING; break;
        case SEND_ON_RX: operands[0]=3; break;
        case RECV_ON_TX: operands[2]=2; break;
        case SINGLE_NEW: ops[1].type=tx; break;
        case CORRECT: break;
    }
    XrXirBlock block = {.count=sizeof(ops)/sizeof(ops[0])};
    XrXirBlock start = {.count=1};
    XrXirInstruction done = {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT};
    XrXirFunction functions[] = {{.name="channels",.name_length=8,.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,.instructions=ops,
        .instruction_count=block.count,.blocks=&block,.block_count=1,.operands=operands,.operand_count=4},
        {.name="start",.name_length=5,.result=XR_XIR_UNIT,.error_type=XR_XIR_NEVER,.instructions=&done,
        .instruction_count=1,.blocks=&start,.block_count=1}};
    XrXirSourceModule owner = {.name=prelude,.name_length=sizeof(prelude)-1,.initializer=1};
    XrXirFunctionIdentity identities[2] = {{0}};
    XrXirDeclarations declarations = {.modules=&owner,.module_count=1,.functions=identities,
        .root_module=UINT32_MAX,.entry_function=UINT32_MAX};
    XrXirModule module = {.stage=XR_XIR_BUILT,.functions=functions,.function_count=2,
        .declarations=&declarations,.types=&types,.linkage_kind=XR_XIR_LIBRARY};
    XrXirArtifact *checked = NULL;
    XrXirConstruction *facts = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_types_structure_verify(context,&types);
    if (status == XR_XIR_OK) status = xir_construction_project(context, &types, &(XrXirSlotFacts){0}, &facts, NULL);
    if (status == XR_XIR_OK) status = xir_check(context,&module,facts,&checked,&diagnostic, NULL);
    if (variant == CORRECT) {
        if (status != XR_XIR_OK) fprintf(stderr,"valid pair: status %u at instruction %u\n",
                                          (unsigned)status,diagnostic.instruction);
        CHECK(status == XR_XIR_OK && checked);
        cold(context,checked);
    } else {
        CHECK(status == XR_XIR_BAD_TYPE && !checked);
    }
    xr_xir_compile_artifact_free(checked);
    xr_xir_compile_construction_free(facts);
}

static void generic_endpoint(const XrXirCompileContext *context, uint32_t kind) {
    XrXirType argument = XR_XIR_I64;
    XrXirType open = (XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType closed = (XrXirType)(open + 1);
    XrXirType other = (XrXirType)(open + 2);
    XrXirTypeNode nodes[] = {
        {.kind=kind,.element=(XrXirType)XR_XIR_TYPE_PARAMETER_BASE,.parameter_span=1},
        {.kind=kind,.element=argument},
        {.kind=kind == XR_XIR_TYPE_SENDER ? XR_XIR_TYPE_RECEIVER : XR_XIR_TYPE_SENDER,.element=argument}
    };
    XrXirTypes types = {.nodes=nodes,.count=3};
    CHECK(xr_xir_compile_types_structure_verify(context,&types)==XR_XIR_OK);
    CHECK(xr_xir_compile_type_substitution_matches_between(context,&types,&types,&argument,1,open,closed)==XR_XIR_OK);
    CHECK(xr_xir_compile_type_substitution_matches_between(context,&types,&types,&argument,1,open,other)==XR_XIR_BAD_TYPE);

    XrXirConstraint bound = {.markers=XR_XIR_CONSTRAINT_SENDABLE|XR_XIR_CONSTRAINT_COPYABLE};
    XrXirGeneric generic = {.constraints=&bound,.parameter_count=1};
    XrXirFunction function = {.error_type=XR_XIR_NEVER};
    XrXirModule module = {.types=&types,.generics=&generic,.functions=&function,.function_count=1};
    XrXirProofContext proof = {.module=&module,.owner={.kind=XR_XIR_CONTEXT_FUNCTION}};
    CHECK(xr_xir_compile_type_markers_prove(context,&proof,open,XR_XIR_CONSTRAINT_SENDABLE)==XR_XIR_OK);
    CHECK(xr_xir_compile_type_use_verify(context,&proof,open)==XR_XIR_OK);
    /* A message reaches more than one reader, so it has to be copyable too. */
    bound.markers=XR_XIR_CONSTRAINT_SENDABLE;
    CHECK(xr_xir_compile_type_use_verify(context,&proof,open)==XR_XIR_BAD_TYPE);
    bound.markers=0;
    CHECK(xr_xir_compile_type_markers_prove(context,&proof,open,XR_XIR_CONSTRAINT_SENDABLE)==XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_type_use_verify(context,&proof,open)==XR_XIR_BAD_TYPE);
}

int main(void) {
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    const XrCompileResourceLimits limits = XR_RESOURCE_DEFAULT_COMPILER_LIMITS;
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    for (EndpointCase variant=CORRECT; variant<=SINGLE_NEW; ++variant) verify_case(&context,variant);
    generic_endpoint(&context,XR_XIR_TYPE_SENDER);
    generic_endpoint(&context,XR_XIR_TYPE_RECEIVER);
    xr_compile_resources_release(context.resources);
    return 0;
}
