/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_checked.c - Hostile packet and independent ownership admission
 *
 * KEY CONCEPT:
 *   A valid digest does not confer declaration or execution authority.
 */
#include "xir/xxir_type_layout.h"
#include "xir_construction_fixture.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_result_access_internal.h"
#include "xir/xxir_intrinsic.h"
#include "xir/xxir_cell_provenance_internal.h"
#include "hir/xhir_escape.h"
#include "base/xsha256.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "xir_consumer_context_owner.h"
#include "xir_checked_fixture.h"
#include "xir_types_fixture.h"
#include "xir_struct_ops_fixture.h"
#include "xir_struct_set_fixture.h"
static void digest_packet(XrXirCheckedPacket *p) {
    XrSHA256Context sha; xr_sha256_init(&sha);
    xr_sha256_update(&sha, p->bytes, 32);
    xr_sha256_update(&sha, p->bytes + 64, p->length - 64);
    xr_sha256_final(&sha, p->bytes + 32);
}
static void put32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t) (n >> (i * 8));
}
static void checked_packet_rejected(const void *bytes,size_t length,const char *caller,unsigned line) {
    XrXirCompileContext probe=consumer_context_ephemeral((XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true});
    XrCompileResourceStats baseline=consumer_context_stats(&probe);
    XrXirArtifact *artifact = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus status=xr_xir_compile_checked_read(&probe,bytes,length,&artifact,&diagnostic);
    if(status==XR_XIR_OK)fprintf(stderr,"packet attack accepted at %s:%u (%zu bytes)\n",caller,line,length);
    CHECK(status != XR_XIR_OK);
    CHECK(!artifact && diagnostic.status != XR_XIR_OK);
    /* Occupied output is a separate preservation check, not the malformed oracle. */
    artifact=(XrXirArtifact *)(uintptr_t)1;
    CHECK(xr_xir_compile_checked_read(&probe, bytes, length, &artifact, NULL)!=XR_XIR_OK);
    CHECK(artifact==(XrXirArtifact *)(uintptr_t)1);
    consumer_context_ephemeral_free(&probe,baseline);
}
#define rejected(bytes,length) checked_packet_rejected(bytes,length,__func__,__LINE__)
static void checked_current_callable_rejected(const void *bytes, size_t length) {
    XrXirCompileContext probe=consumer_context_ephemeral((XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true});
    const XrCompileResourceStats baseline=consumer_context_stats(&probe);
    XrXirArtifact *artifact=NULL;
    XrXirDiagnostic diagnostic={0};
    CHECK(xr_xir_compile_checked_read(&probe,bytes,length,&artifact,&diagnostic)==XR_XIR_BAD_TYPE);
    CHECK(!artifact && diagnostic.status==XR_XIR_BAD_TYPE);
    CHECK(consumer_context_stats(&probe).held_bytes==baseline.held_bytes);
    artifact=(XrXirArtifact *)(uintptr_t)1;
    CHECK(xr_xir_compile_checked_read(&probe,bytes,length,&artifact,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(artifact==(XrXirArtifact *)(uintptr_t)1);
    CHECK(consumer_context_stats(&probe).held_bytes==baseline.held_bytes);
    consumer_context_ephemeral_free(&probe,baseline);
}
static void boundaries(XrXirCheckedPacket *packet) {
    for (size_t i = 0; i < packet->length; ++i) rejected(packet->bytes, i);
    for (size_t i = 0; i < packet->length; ++i) {
        packet->bytes[i] ^= 1; rejected(packet->bytes, packet->length); packet->bytes[i] ^= 1;
    }
    uint8_t *trailing = xr_malloc(packet->length + 1); CHECK(trailing);
    memcpy(trailing, packet->bytes, packet->length); trailing[packet->length] = 0;
    rejected(trailing, packet->length + 1);
    XrXirCheckedPacket extra = {trailing, packet->length + 1};
    put32(trailing + 24, (uint32_t) (extra.length - 64)); digest_packet(&extra);
    rejected(trailing, extra.length); xr_free(trailing);
    const size_t fields[] = {8, 12, 16, 20, 64, 68, 72, 76};
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint8_t saved[4]; memcpy(saved, packet->bytes + fields[i], 4);
        put32(packet->bytes + fields[i], UINT32_MAX); digest_packet(packet);
        rejected(packet->bytes, packet->length);
        memcpy(packet->bytes + fields[i], saved, 4); digest_packet(packet);
    }
    XrXirCompileContext budget = consumer_context_default(); XrXirArtifact *decoded = NULL;
    for (unsigned i = 0; i < 6; ++i) {
        budget = consumer_context_default();
        XrCompileResourceStats bootstrap=consumer_context_stats(&budget);
        if (i == 0) budget.limits.functions = 0;
        if (i == 1) budget.limits.blocks = 0;
        if (i == 2) budget.limits.instructions = 0;
        if (i == 3) budget = consumer_context_limits((XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE,bootstrap.held_bytes,true});
        if (i == 4) budget.limits.functions = 7;
        if (i == 5) budget.limits.parameters = 1;
        XrXirStatus status = xr_xir_compile_checked_read(&budget, packet->bytes, packet->length, &decoded, NULL);
        XrXirStatus expected=i==3?XR_XIR_MEMORY_LIMIT:XR_XIR_BUDGET;
        if (status != expected) fprintf(stderr, "budget case %u returned %d\n", i, status);
        CHECK(status == expected);
        CHECK(!decoded);
    }
}
static uint32_t wire32(const uint8_t *p) {
    return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}
static uint32_t packet32(const XrXirCheckedPacket *packet, size_t offset) {
    CHECK(offset <= packet->length && packet->length - offset >= 4);
    return wire32(packet->bytes + offset);
}
typedef struct CheckedPacketFunction {
    size_t result,blocks,instructions,operands,end;
    uint32_t block_count,instruction_count,operand_count;
} CheckedPacketFunction;
static size_t packet_span(const XrXirCheckedPacket *packet,size_t at,size_t count,size_t width) {
    CHECK(width && at<=packet->length && count<=(packet->length-at)/width);
    return at+count*width;
}
static size_t packet_lexical_size(const XrXirCheckedPacket *packet,const XirLexicalProgram *program) {
    size_t bytes=4;
    for (uint32_t f=0;f<program->function_count;++f) {
        const XirLexicalFunction *row=&program->functions[f];
        bytes=packet_span(packet,bytes,3,4);
        bytes=packet_span(packet,bytes,row->scope_count,8);
        bytes=packet_span(packet,bytes,row->binding_count,56);
        bytes=packet_span(packet,bytes,row->event_count,44);
    }
    return bytes;
}
static size_t packet_lexical(const XrXirCheckedPacket *packet,size_t at,const XirLexicalProgram *program) {
    CHECK(packet32(packet,at)==program->function_count);at=packet_span(packet,at,1,4);
    for (uint32_t f=0;f<program->function_count;++f) {
        const XirLexicalFunction *row=&program->functions[f];
        CHECK(packet32(packet,at)==row->scope_count);
        at=packet_span(packet,at+4,row->scope_count,8);
        CHECK(packet32(packet,at)==row->binding_count);
        at=packet_span(packet,at+4,row->binding_count,56);
        CHECK(packet32(packet,at)==row->event_count);
        at=packet_span(packet,at+4,row->event_count,44);
    }
    return at;
}
static CheckedPacketFunction packet_function(const XrXirCheckedPacket *packet,uint32_t index) {
    CHECK(index<packet32(packet,68));size_t at=76;
    CheckedPacketFunction row={0};
    for(uint32_t f=0;f<=index;++f) {
        at=packet_span(packet,at+4,packet32(packet,at),1);
        at=packet_span(packet,at+4,packet32(packet,at),4);
        at=packet_span(packet,at+4,packet32(packet,at),4);
        at=packet_span(packet,at+4,packet32(packet,at),4);
        row.result=at;at=packet_span(packet,at,2,4);
        row.block_count=packet32(packet,at);row.blocks=at+4;
        at=packet_span(packet,row.blocks,row.block_count,12);
        row.instruction_count=packet32(packet,at);row.instructions=at+4;
        at=packet_span(packet,row.instructions,row.instruction_count,40);
        row.operand_count=packet32(packet,at);row.operands=at+4;
        at=packet_span(packet,row.operands,row.operand_count,4);row.end=at;
    }
    return row;
}
static size_t packet_slots(const XrXirCheckedPacket *packet) {
    uint32_t functions=packet32(packet,68);CHECK(functions && packet32(packet,72)==1);
    size_t at=packet_function(packet,functions-1).end;
    uint32_t modules=packet32(packet,at);at=packet_span(packet,at,5,4);
    for(uint32_t m=0;m<modules;++m) {
        at=packet_span(packet,at+4,packet32(packet,at),1);
        at=packet_span(packet,at+4,packet32(packet,at),4);
        at=packet_span(packet,at,3,4);
    }
    return packet_span(packet,at,functions,48);
}
static size_t packet_find_fields(const XrXirCheckedPacket *packet,const uint32_t *fields,size_t count) {
    uint8_t expected[256];CHECK(count && count<=sizeof(expected)/4);
    for(size_t i=0;i<count;++i)put32(expected+i*4,fields[i]);
    size_t found=0,length=count*4;unsigned matches=0;
    for(size_t at=64;at+length<=packet->length;++at) {
        if(!memcmp(packet->bytes+at,expected,length)){found=at;++matches;}
    }
    CHECK(matches==1);return found;
}
static void declaration_attacks(XrXirCheckedPacket *packet) {
    CHECK(packet32(packet, 64) == 0);
    uint32_t functions = packet32(packet, 68);
    CHECK(functions);size_t at=packet_function(packet,functions-1).end;
    size_t declarations = at, dependencies = 0, initializer = 0;
    uint32_t modules = packet32(packet, at), slots = packet32(packet, at + 4);
    at += 20;
    for (uint32_t m = 0; m < modules; ++m) {
        at += 4 + packet32(packet, at);
        uint32_t count = packet32(packet, at); at += 4;
        if (!m) dependencies = at;
        at += (size_t) count * 4;
        if (!m) initializer = at;
        at += 12; /* Initializer, lexical scope and storage requirement. */
    }
    size_t identities = at, slot_data = packet_slots(packet);
    size_t literal_data = slot_data + (size_t) slots * 12;
    const size_t offsets[] = {declarations, declarations + 12, declarations + 16,
        dependencies + 4, initializer, identities + 4 * 48 + 4, slot_data, literal_data + 4, identities + 4 * 48 + 8};
    const uint32_t values[] = {UINT32_MAX, 1, 0, 1, 3, 0, 1, UINT32_MAX, 1};
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        CHECK(offsets[i] + 4 <= packet->length);
        CHECK(packet32(packet,offsets[i])!=values[i]);
        uint8_t saved[4]; memcpy(saved, packet->bytes + offsets[i], 4);
        put32(packet->bytes + offsets[i], values[i]); digest_packet(packet);
        rejected(packet->bytes, packet->length);
        memcpy(packet->bytes + offsets[i], saved, 4); digest_packet(packet);
    }
}
static void semantic_attacks(XrXirCheckedPacket *packet) {
    CheckedPacketFunction row=packet_function(packet,0);
    CHECK(row.block_count==1 && row.instruction_count==5 &&
        packet32(packet,row.instructions)==XR_XIR_CONST_STRING &&
        packet32(packet,row.instructions+40)==XR_XIR_CELL_NEW);
    const size_t offsets[] = {row.result,row.blocks,row.blocks+4,row.instructions-4,
        row.instructions,row.instructions+4,row.instructions+8,row.instructions+16,
        row.instructions+40,row.instructions+48,row.instructions+128};
    const uint32_t values[] = {99, 1, 3, UINT32_MAX, XR_XIR_SCALAR_COPY, 99, 9, 1, XR_XIR_CONST_INT, 4, 99};
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        uint8_t saved[4]; memcpy(saved, packet->bytes + offsets[i], 4);
        put32(packet->bytes + offsets[i], values[i]); digest_packet(packet);
        rejected(packet->bytes, packet->length);
        memcpy(packet->bytes + offsets[i], saved, 4); digest_packet(packet);
    }
}
static void wire_target_attacks(XrXirCheckedPacket *packet) {
    const XrXirTarget host = xr_xir_target_host();
    const uint32_t host_word = host.os | (host.architecture << 8) | (host.abi_version << 16);
    CHECK(packet32(packet,20) == host_word);
    const uint32_t foreign_os = host.os == XR_TARGET_QUERY_VALUE_OS_WINDOWS ?
        XR_TARGET_QUERY_VALUE_OS_LINUX : XR_TARGET_QUERY_VALUE_OS_WINDOWS;
    const uint32_t foreign_machine = host.architecture == XR_TARGET_QUERY_VALUE_ARCH_X86_64 ?
        XR_TARGET_QUERY_VALUE_ARCH_AARCH64 : XR_TARGET_QUERY_VALUE_ARCH_X86_64;
    const uint32_t attacks[] = {0, (host_word & 0xffffff00u) | foreign_os,
        (host_word & 0xffff00ffu) | (foreign_machine << 8), host_word ^ (1u << 16)};
    for (size_t i=0; i<sizeof(attacks)/sizeof(attacks[0]); ++i) {
        put32(packet->bytes+20, attacks[i]);
        digest_packet(packet);
        XrXirArtifact *rejected_target = NULL;
        XrXirDiagnostic diagnostic = {0};
        CHECK(xr_xir_compile_checked_read(suite_context, packet->bytes, packet->length,
            &rejected_target, &diagnostic) == XR_XIR_BAD_LAYOUT);
        CHECK(!rejected_target && diagnostic.status == XR_XIR_BAD_LAYOUT);
    }
    put32(packet->bytes+20, host_word);
    digest_packet(packet);
}

static void byte_order(void) {
    XrXirInstruction ops[]={{XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},INT64_MIN,{0}},
        {XR_XIR_RETURN,XR_XIR_UNIT,{0},{0},0,{0}}};
    XrXirBlock block={.count=2};
    XrXirFunction function={"n",1,NULL,0,XR_XIR_I64,&block,1,ops,2,NULL,0,.error_type=XR_XIR_NEVER};
    XrXirModule built={XR_XIR_BUILT,&function,1,NULL,NULL,NULL,NULL,XR_XIR_PROGRAM,NULL};
    XrXirArtifact *checked=NULL,*decoded=NULL;
    CHECK(xir_fixture_check(suite_context,&built,&checked,NULL)==XR_XIR_OK);
    CHECK(!xr_xir_compile_artifact_module(checked)->provenance);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    wire_target_attacks(&packet);
    CHECK(packet32(&packet,64)==XR_XIR_PROGRAM && packet32(&packet,68)==1 && packet32(&packet,72)==0);
    /* One literal function row, independent of header identity and producer
     * buffers: no parameter or qualifier ordinals, Never and two operations. */
    uint8_t original[129]={0};
    put32(original,1);original[4]='n';put32(original+17,XR_XIR_I64);
    put32(original+21,XR_XIR_NEVER);put32(original+25,1);put32(original+33,2);
    put32(original+41,2);put32(original+45,XR_XIR_CONST_INT);put32(original+49,XR_XIR_I64);
    original[76]=128;put32(original+85,XR_XIR_RETURN);
    const size_t row=76,instruction=row+45;
    CHECK(packet.length>=row+sizeof(original) && !memcmp(packet.bytes+row,original,sizeof(original)));
    for(unsigned extra=32;extra<=36;extra+=4) {
        put32(packet.bytes+instruction+extra,1);digest_packet(&packet);rejected(packet.bytes,packet.length);
        memcpy(packet.bytes+row,original,sizeof(original));digest_packet(&packet);
    }
    put32(packet.bytes+instruction+40,XR_XIR_THROW);digest_packet(&packet);rejected(packet.bytes,packet.length);
    memcpy(packet.bytes+row,original,sizeof(original));digest_packet(&packet);
    /* A cancelled wait enters neither the entry block nor a missing one. */
    for(uint32_t unwind=1;unwind<=2;++unwind) {
        put32(packet.bytes+row+37,unwind);digest_packet(&packet);rejected(packet.bytes,packet.length);
        memcpy(packet.bytes+row,original,sizeof(original));digest_packet(&packet);
    }
    /* Reinsert a fourth word into the block row and sign the larger
     * packet. Even a zero handler must not qualify in the current schema. */
    CHECK(packet.length<=UINT32_MAX-4);
    XrXirCheckedPacket stale={xr_malloc(packet.length+4),packet.length+4};
    CHECK(stale.bytes);
    memcpy(stale.bytes,packet.bytes,row+37);
    memcpy(stale.bytes+row+41,packet.bytes+row+37,packet.length-(row+37));
    put32(stale.bytes+24,(uint32_t)(stale.length-64));
    for(uint32_t handler=0;handler<=2;++handler) {
        put32(stale.bytes+row+37,handler);digest_packet(&stale);rejected(stale.bytes,stale.length);
    }
    xr_free(stale.bytes);
    put32(packet.bytes+row+17,XR_XIR_U8);put32(packet.bytes+instruction+4,XR_XIR_U8);
    memset(packet.bytes+instruction+24,0,8);put32(packet.bytes+instruction+24,256);
    digest_packet(&packet);rejected(packet.bytes,packet.length);
    put32(packet.bytes+instruction+24,255);digest_packet(&packet);
    XrXirArtifact *narrow=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&narrow,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(narrow);narrow=NULL;
    memcpy(packet.bytes+row,original,sizeof(original));digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,NULL)==XR_XIR_OK);
    memset(packet.bytes,0xcc,packet.length);xr_xir_compile_checked_packet_free(&packet);
    const XrXirFunction *owned=xr_xir_compile_artifact_module(decoded)->functions;
    CHECK(owned->error_type==XR_XIR_NEVER && owned->instructions[0].immediate==INT64_MIN);
    CHECK(xr_xir_compile_artifact_verify(decoded,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
}
static void callable_contracts(void) {
    XrXirArtifact *checked = callable_fixture(suite_context), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    const uint32_t signature_wire[] = {3,0,0,
        XR_XIR_TYPE_CALLABLE,0,1,XR_XIR_I64,0,0,XR_XIR_STRING,XR_XIR_NEVER,XR_XIR_CALLABLE_ROOT_UNRESOLVED,
        XR_XIR_TYPE_CALLABLE,0,1,256,0,0,256,XR_XIR_NEVER,XR_XIR_CALLABLE_ROOT_UNRESOLVED,
        XR_XIR_TYPE_CALLABLE,0,0,XR_XIR_UNIT,XR_XIR_NEVER,XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    (void)packet_find_fields(&packet,signature_wire,sizeof(signature_wire)/sizeof(*signature_wire));
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL; memset(packet.bytes, 0xCC, packet.length); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    XrXirModule module = *xr_xir_compile_artifact_module(closed);
    CHECK(!module.generics && module.types->count == 3);
    const XrXirTypeNode *nested = xr_xir_callable_signature(module.types, (XrXirType) 257);
    CHECK(nested && nested->parameter_count == 1 && nested->parameters[0].type == 256 && nested->result == 256 && nested->flags == 8u);
    CHECK(module.functions[1].result == XR_XIR_CONSTRUCTED_TYPE_BASE + 1);
    XrXirCompileContext sendable_budget = consumer_context_default();
    CHECK(xr_xir_compile_type_satisfies(&sendable_budget, &module, 0, (XrXirType) XR_XIR_CONSTRUCTED_TYPE_BASE, (XrXirConstraint){.markers = XR_XIR_CONSTRAINT_SENDABLE}) == XR_XIR_BAD_TYPE);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK && lowered);
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);lowered=NULL;
    XrXirTypeNode signatures[3]; memcpy(signatures, module.types->nodes, sizeof(signatures));
    XrXirCallableParameter parameter = signatures[0].parameters[0]; signatures[0].parameters = &parameter;
    XrXirTypes types = {signatures, 3, NULL, NULL}; module.types = &types;
    for (unsigned attack = 0; attack < 10; ++attack) {
        XrXirTypeNode saved = signatures[2];
        if (attack == 0) signatures[0].flags = 1;
        if (attack == 1) parameter.mode = 1;
        if (attack == 2) parameter.type = XR_XIR_UNIT;
        if (attack == 3) parameter.type = (XrXirType) XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (attack == 4) parameter.type = (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + 1);
        if (attack == 5) parameter.type = (XrXirType) 255;
        if (attack == 6) parameter.type = (XrXirType) XR_XIR_TYPE_PARAMETER_BASE;
        if (attack == 7) signatures[2] = signatures[0];
        if (attack == 8) types.count = 0;
        if (attack == 9) signatures[2].parameters = &parameter;
        CHECK(xir_fixture_verify(suite_context, &module, NULL) != XR_XIR_OK);
        parameter = (XrXirCallableParameter) {XR_XIR_I64, 0,0};
        signatures[0].flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED; signatures[2] = saved; types.count = 3;
    }
    CHECK(xir_fixture_verify(suite_context, &module, NULL) == XR_XIR_OK);
    XrXirCompileContext budget = consumer_context_default(); budget.limits.parameters = 1;
    CHECK(xir_fixture_verify(&budget, &module, NULL) == XR_XIR_BUDGET);
    xr_xir_compile_artifact_free(closed);closed=NULL;
}
static void function_ir_rejections(void) {
    XrXirArtifact *checked = function_ir_fixture(suite_context);
    XrXirModule module = *xr_xir_compile_artifact_module(checked);
    XrXirFunction functions[3]; memcpy(functions, module.functions, sizeof(functions));
    XrXirInstruction ops[4]; memcpy(ops, functions[1].instructions, sizeof(ops));
    uint32_t argument = 1;
    functions[1].instructions = ops; functions[1].operands = &argument; module.functions = functions;
    for (unsigned attack = 0; attack < 11; ++attack) {
        XrXirInstruction saved[4]; memcpy(saved, ops, sizeof(saved));
        if (attack == 0) ops[0].type = (XrXirType) 257;
        if (attack == 1) ops[0].immediate = 99;
        if (attack == 2) ops[0].immediate = 0;
        if (attack == 3) ops[0].immediate = 1;
        if (attack == 4) ops[2].immediate = 2;
        if (attack == 5) ops[2].immediate = 3;
        if (attack == 6) ops[2].args[1] = 0;
        if (attack == 7) argument = 0;
        if (attack == 8) ops[2].type = XR_XIR_BOOL;
        if (attack == 9) ops[0].targets[1] = 2;
        if (attack == 10) ops[2].immediate = -1;
        CHECK(xir_fixture_verify(suite_context, &module, NULL) != XR_XIR_OK);
        memcpy(ops, saved, sizeof(ops)); argument = 1;
    }
    CHECK(xir_fixture_verify(suite_context, &module, NULL) == XR_XIR_OK);
    XrXirArtifact *closed = NULL, *lowered = NULL;
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    const XrXirModule *specialized = xr_xir_compile_artifact_module(closed);
    CHECK(!specialized->generics && specialized->function_count == 3);
    CHECK(specialized->functions[1].instructions[0].op == XR_XIR_FUNCTION_REF);
    CHECK(specialized->functions[2].parameters[0] == XR_XIR_I64);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);lowered=NULL; xr_xir_compile_artifact_free(closed);closed=NULL;
    xr_xir_compile_artifact_free(checked);checked=NULL;
}
static void generic_callable_depth(void) {
    XrXirArtifact *checked = generic_callable_fixture(suite_context);
    XrXirModule module = *xr_xir_compile_artifact_module(checked);
    XrXirTypeNode signatures[258] = {0};
    for (uint32_t i = 0; i < 129; ++i) {
        signatures[i].kind = XR_XIR_TYPE_CALLABLE;
        signatures[129+i].kind = XR_XIR_TYPE_CALLABLE;
        signatures[i].element=signatures[129+i].element=XR_XIR_NEVER;
        signatures[i].flags = signatures[129+i].flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED;
        signatures[i].result = (XrXirType) (i ? XR_XIR_CONSTRUCTED_TYPE_BASE+i-1 : XR_XIR_TYPE_PARAMETER_BASE);
        signatures[i].parameter_span = 1;
        signatures[129+i].result = i ? (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+129+i-1) : XR_XIR_STRING;
    }
    XrXirTypes table = {signatures,258, NULL, NULL}; module.types = &table;
    XrXirCompileContext budget = consumer_context_default();
    CHECK(xr_xir_compile_types_structure_verify(&budget, &table) == XR_XIR_OK);
    const XrXirInstruction *call = &module.functions[0].instructions[0];
    CHECK(xr_xir_compile_call_type_matches(&budget, &module, 0, call, (XrXirType)256, (XrXirType)385) == XR_XIR_OK);
    CHECK(xr_xir_compile_call_type_matches(&budget, &module, 0, call, (XrXirType)384, (XrXirType)513) == XR_XIR_OK);
    signatures[129].result = XR_XIR_I64;
    CHECK(xr_xir_compile_call_type_matches(&budget, &module, 0, call, (XrXirType)384, (XrXirType)513) == XR_XIR_BAD_TYPE);
    signatures[129].result = XR_XIR_STRING;
    XrXirCompileContext measure=consumer_context_ephemeral((XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true});
    XrCompileResourceStats baseline=consumer_context_stats(&measure);
    CHECK(xr_xir_compile_call_type_matches(&measure,&module,0,call,(XrXirType)384,(XrXirType)513)==XR_XIR_OK);
    XrCompileResourceStats required=consumer_context_stats(&measure);
    CHECK(required.held_bytes==baseline.held_bytes);
    consumer_context_ephemeral_free(&measure,baseline);
    CHECK(required.peak_bytes>baseline.held_bytes);
    for (unsigned minus=0;minus<2;++minus) {
        XrCompileResourceLimits limits={XR_COMPILE_MEMORY_FINITE,required.peak_bytes-minus,true};
        XrXirCompileContext tight=consumer_context_ephemeral(limits);
        XrCompileResourceStats before=consumer_context_stats(&tight);
        CHECK(xr_xir_compile_call_type_matches(&tight,&module,0,call,(XrXirType)384,(XrXirType)513)==(minus?XR_XIR_MEMORY_LIMIT:XR_XIR_OK));
        consumer_context_ephemeral_free(&tight,before);
    }
    xr_xir_compile_artifact_free(checked);checked=NULL;
}
static void generic_callable_contracts(void) {
    XrXirArtifact *checked = generic_callable_fixture(suite_context), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    const uint32_t row[]={XR_XIR_TYPE_CALLABLE,1,1,XR_XIR_TYPE_PARAMETER_BASE,0,0,
        XR_XIR_TYPE_PARAMETER_BASE,XR_XIR_NEVER,XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    size_t span=packet_find_fields(&packet,row,sizeof(row)/sizeof(*row))+4;
    put32(packet.bytes+span,0);digest_packet(&packet);
    rejected(packet.bytes,packet.length);
    put32(packet.bytes+span,1);digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    XrXirModule module = *xr_xir_compile_artifact_module(decoded);
    XrXirFunction functions[2]; memcpy(functions,module.functions,sizeof(functions)); module.functions = functions;
    XrXirType wrong[] = {(XrXirType)256,XR_XIR_STRING};
    const XrXirType *saved = functions[0].parameters; functions[0].parameters = wrong;
    CHECK(xir_fixture_verify(suite_context, &module, NULL) == XR_XIR_BAD_TYPE);
    functions[0].parameters = saved;
    XrXirTypeNode signatures[2]; memcpy(signatures,module.types->nodes,sizeof(signatures));
    XrXirTypes table = {signatures,2, NULL, NULL}; module.types = &table;
    XrXirCallableParameter bad = {(XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+1),0,0};
    signatures[0].parameters = &bad; signatures[0].parameter_span = 2;
    CHECK(xir_fixture_verify(suite_context, &module, NULL) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirModule *m = xr_xir_compile_artifact_module(closed);
    CHECK(!m->generics && m->types->count == 1 && !m->types->nodes[0].parameter_span);
    CHECK(m->functions[0].parameters[0] == 256 && m->functions[1].parameters[0] == 256);
    CHECK(m->functions[1].instructions[0].op == XR_XIR_CALL_INDIRECT && m->functions[1].instructions[0].type == XR_XIR_STRING);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);lowered=NULL; xr_xir_compile_artifact_free(closed);closed=NULL;
}
#include "xir_capture_fixture.h"
static void capture_rejections(void) {
    XrXirArtifact *lowered = capture_fixture(suite_context, false); xr_xir_compile_artifact_free(lowered);lowered=NULL;
    for (unsigned mode = 0; mode < 8; ++mode) {
        XrXirArtifact *checked = capture_checked(suite_context, false);
        XrXirModule *m = (XrXirModule *) xr_xir_compile_artifact_module(checked);
        XrXirFunction *make = (XrXirFunction *) &m->functions[2];
        XrXirInstruction *ops = (XrXirInstruction *) make->instructions;
        switch (mode) {
        case 0: ops[1].args[1] = 3; break;
        case 1: ops[1].args[0] = 2; break;
        case 2:
            ((uint32_t *) make->operands)[0] = 2; make->operand_count = 1;
            ops[2] = ops[0]; ops[3].args[0] = 1; break;
        case 3: ((uint32_t *) make->operands)[1] = 0; break;
        case 4: ((XrXirType *) m->generics[2].arguments)[0] = XR_XIR_I64; break;
        case 5: ops[1].immediate = 0; break;
        case 6:
            ops[2] = ops[1]; ops[1] = (XrXirInstruction) {XR_XIR_LOCAL_NEW,XR_XIR_STRING,{0},{0},0, {0}};
            make->operand_count = 1; ((uint32_t *) make->operands)[0] = 1; break;
        case 7: ((XrXirTypeNode *) m->types->nodes)[0].result = XR_XIR_I64; break;
        }
        XrXirStatus status = xr_xir_compile_artifact_verify(checked, NULL);
        CHECK(status != XR_XIR_OK);
        if (mode == 3 || mode == 4 || mode == 7) CHECK(status == XR_XIR_BAD_TYPE);
        if (mode == 2) CHECK(status == XR_XIR_BAD_DOMINANCE);
        if (mode == 6) CHECK(status == XR_XIR_BAD_VALUE);
        XrXirCheckedPacket packet = {0};
        CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) != XR_XIR_OK && !packet.bytes);
        xr_xir_compile_artifact_free(checked);checked=NULL;
    }
}
static void capture_packet_rejection(void) {
    XrXirArtifact *checked = capture_checked(suite_context, false), *decoded = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    const uint32_t fields[] = {XR_XIR_FUNCTION_REF,256,0,1,0,0,5,0,0,1};
    uint8_t record[40];
    for (unsigned i = 0; i < 10; ++i) put32(record+4*i,fields[i]);
    size_t found = 0; unsigned matches = 0;
    for (size_t p = 64; p + sizeof(record) <= packet.length; ++p)
        if (!memcmp(packet.bytes+p,record,sizeof(record))) { found = p; ++matches; }
    CHECK(matches == 1);
    put32(packet.bytes+found+12,2); digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_BAD_TYPE && !decoded);
    put32(packet.bytes+found+12,1); digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    xr_xir_compile_checked_packet_free(&packet);
}
/* A partial binding cannot alter the callee's declaration contract. The same
 * body may use an environment parameter only with explicit lexical ownership. */
static void nonescape_bound_prefix(void) {
    XrXirType callable = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType thunk = XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    XrXirTypeNode nodes[] = {
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=callable,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED}
    };
    XrXirTypes types = {.nodes=nodes,.count=2};
    XrXirInstruction root[] = {
        {.op=XR_XIR_FUNCTION_REF,.type=callable,.immediate=2},
        {.op=XR_XIR_FUNCTION_REF,.type=thunk,.args={0,1},.immediate=1},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT}
    };
    XrXirInstruction leak[] = {{.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={0}}};
    XrXirInstruction leaf[] = {{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={0}}};
    XrXirBlock blocks[] = {{.count=3},{.count=1},{.count=2}};
    uint32_t operand=0, escaping=0;
    XrXirFunction functions[] = {
        {.name="root",.name_length=4,.result=XR_XIR_UNIT,.blocks=&blocks[0],.block_count=1,
            .instructions=root,.instruction_count=3,.operands=&operand,.operand_count=1,.error_type=XR_XIR_NEVER},
        {.name="leak",.name_length=4,.parameters=&callable,.parameter_count=1,.result=callable,
            .blocks=&blocks[1],.block_count=1,.instructions=leak,.instruction_count=1,.error_type=XR_XIR_NEVER,
            .escaping_parameter_count=1,.escaping_parameters=&escaping},
        {.name="leaf",.name_length=4,.result=XR_XIR_I64,.blocks=&blocks[2],.block_count=1,
            .instructions=leaf,.instruction_count=2,.error_type=XR_XIR_NEVER}
    };
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirFunctionIdentity identities[3]={{0}};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=2};
    XrXirModule built={.stage=XR_XIR_BUILT,.functions=functions,.function_count=3,
        .declarations=&declarations,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    XrXirArtifact *checked=NULL,*decoded=NULL,*closed=NULL;
    XrXirDiagnostic diagnostic={0};
    XrXirStatus admitted=xir_fixture_check(suite_context,&built,&checked,&diagnostic);
    if(admitted!=XR_XIR_OK)fprintf(stderr,"bound prefix status%u function%u block%u instruction%u reason%u\n",
        (unsigned)admitted,diagnostic.function,diagnostic.block,diagnostic.instruction,(unsigned)diagnostic.reason);
    CHECK(admitted==XR_XIR_OK && checked);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(checked,&packet,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,NULL)==XR_XIR_OK);
    CHECK(decoded->module.functions[1].escaping_parameter_count==1 &&
        decoded->module.functions[1].escaping_parameters[0]==0);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(checked);checked=NULL;

    functions[1].escaping_parameter_count=0;functions[1].escaping_parameters=NULL;
    CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
    CHECK(diagnostic.function==1 && diagnostic.instruction==0);
    identities[1].capture_owner=1;identities[1].capture_count=1;
    admitted=xir_fixture_check(suite_context,&built,&checked,&diagnostic);
    if(admitted!=XR_XIR_OK)fprintf(stderr,"hidden prefix status%u function%u block%u instruction%u reason%u\n",
        (unsigned)admitted,diagnostic.function,diagnostic.block,diagnostic.instruction,(unsigned)diagnostic.reason);
    CHECK(admitted==XR_XIR_OK && checked);
    CHECK(xr_xir_compile_checked_write(checked,&packet,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(checked,&closed,NULL,NULL)==XR_XIR_OK && closed);
    bool found=false;
    for(uint32_t f=0;f<closed->module.function_count;++f) {
        if(!closed->module.declarations->functions[f].capture_owner)continue;
        CHECK(closed->module.declarations->functions[f].capture_owner<=f &&
            closed->module.declarations->functions[f].capture_count==1);found=true;
    }
    CHECK(found);xr_xir_compile_artifact_free(closed);closed=NULL;
    xr_xir_compile_artifact_free(checked);checked=NULL;
    uint8_t identity[48]={0};put32(identity+36,1);put32(identity+40,1);
    size_t at=0;unsigned matches=0;
    for(size_t p=64;p+sizeof(identity)<=packet.length;++p)
        if(!memcmp(packet.bytes+p,identity,sizeof(identity))){at=p;++matches;}
    CHECK(matches==1);
    put32(packet.bytes+at+40,2);digest_packet(&packet);rejected(packet.bytes,packet.length);
    put32(packet.bytes+at+40,1);put32(packet.bytes+at+36,2);digest_packet(&packet);rejected(packet.bytes,packet.length);
    put32(packet.bytes+at+36,1);digest_packet(&packet);
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,NULL)==XR_XIR_OK && decoded);
    xr_xir_compile_artifact_free(decoded);xr_xir_compile_checked_packet_free(&packet);

    identities[1].capture_owner=identities[1].capture_count=0;
    XrXirInstruction local[] = {
        {.op=XR_XIR_FUNCTION_REF,.type=callable,.immediate=2},
        {.op=XR_XIR_LOCAL_NEW,.type=callable,.args={1}},
        {.op=XR_XIR_PLACE_WRITE,.type=XR_XIR_UNIT,.args={2,0}},
        {.op=XR_XIR_LOCAL_READ,.type=callable,.args={2}},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={4}}
    };
    blocks[1].count=5;functions[1].instructions=local;functions[1].instruction_count=5;
    CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
    CHECK(diagnostic.function==1 && diagnostic.instruction==4);
}
typedef struct NonescapeFixtureOwner {
    XrHirEscapeBuilder *builder;
    XrHirEscapeFacts *facts;
} NonescapeFixtureOwner;
static XrXirStatus nonescape_fixture_observe(void *context,const XrXirModule *module,
    uint32_t function,uint32_t instruction,const XrXirInstruction *op) {
    (void)module;
    NonescapeFixtureOwner *owner=context;
    return xr_hir_escape_builder_observe(owner->builder,function,instruction,op);
}
static XrXirStatus nonescape_fixture_points(void *context,const XirExecutionOwner *execution,
    XirStorageFlow *storage,bool final,bool *ready) {
    NonescapeFixtureOwner *owner=context;
    return xr_hir_escape_builder_prepare_points(owner->builder,storage,execution,final,ready);
}
static XrXirStatus nonescape_fixture_finish(void *context,const XirExecutionOwner *execution,
    XirStorageFlow *storage,const XirRestrictionReceiver *receiver) {
    NonescapeFixtureOwner *owner=context;
    XrHirEscapeDiagnostic diagnostic={0};
    XrXirStatus status=xr_hir_escape_builder_finish(owner->builder,storage,execution,&diagnostic,&owner->facts);
    if(status==XR_XIR_OK) {
        XirRestrictionView view;
        status=xr_hir_escape_facts_view(owner->facts,&view);
        if(status==XR_XIR_OK)status=receiver && receiver->accept ? receiver->accept(receiver->context,&view) : XR_XIR_BAD_STRUCTURE;
    }
    return status;
}
static XrXirStatus nonescape_fixture_facts(const XrXirCompileContext *context,
    const XrXirModule *module,XrHirEscapeFacts **output) {
    if(!output || *output)return XR_XIR_BAD_STRUCTURE;
    XrXirConstruction *construction=NULL;
    XrXirEffects *pending=NULL;
    NonescapeFixtureOwner owner={0};
    XrXirStatus status=xir_fixture_module_construction(context,module,&construction);
    XirEffectInput input={module,construction,NULL};
    if(status==XR_XIR_OK)status=xir_compile_structure_verify_input(context,input,NULL);
    if(status==XR_XIR_OK)status=xr_hir_escape_builder_new(context,module,NULL,NULL,&owner.builder);
    if(status==XR_XIR_OK) {
        XrXirRootRefiner refiner={.context=&owner,.observe=nonescape_fixture_observe,
            .points=nonescape_fixture_points,.prepare=nonescape_fixture_finish};
        status=xir_effects_prepare_verified_input(context,input,&refiner,&pending,NULL);
    }
    xr_xir_compile_effects_free(pending);
    xr_hir_escape_builder_free(owner.builder);
    xr_xir_compile_construction_free(construction);
    if(status!=XR_XIR_OK) {xr_hir_escape_facts_free(owner.facts);return status;}
    *output=owner.facts;return XR_XIR_OK;
}
static void nonescape_cell_capture_contract(void) {
    XrCompileResourceStats baseline=consumer_context_stats(suite_context);
    XrXirType cell=XR_XIR_CONSTRUCTED_TYPE_BASE,callable=XR_XIR_CONSTRUCTED_TYPE_BASE+1;
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CELL,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED}};
    XrXirTypes types={.nodes=nodes,.count=2};
    XrXirInstruction done={.op=XR_XIR_RETURN,.type=XR_XIR_UNIT};
    XrXirInstruction caller[]={
        {.op=XR_XIR_FUNCTION_REF,.type=callable,.args={0,1},.immediate=2},
        {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={2}}};
    XrXirInstruction reader[]={
        {.op=XR_XIR_CELL_READ,.type=XR_XIR_I64,.args={0}},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={1}}};
    XrXirInstruction entry[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={0}}};
    XrXirBlock blocks[]={{.count=1},{.count=3},{.count=2},{.count=2}};
    uint32_t operands[]={0,0};
    XrXirFunction functions[]={
        {.name="init",.name_length=4,.result=XR_XIR_UNIT,.blocks=&blocks[0],.block_count=1,
            .instructions=&done,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="outer",.name_length=5,.parameters=&cell,.parameter_count=1,.result=XR_XIR_I64,
            .blocks=&blocks[1],.block_count=1,.instructions=caller,.instruction_count=3,
            .operands=operands,.operand_count=1,.error_type=XR_XIR_NEVER},
        {.name="reader",.name_length=6,.parameters=&cell,.parameter_count=1,.result=XR_XIR_I64,
            .blocks=&blocks[2],.block_count=1,.instructions=reader,.instruction_count=2,.error_type=XR_XIR_NEVER},
        {.name="entry",.name_length=5,.result=XR_XIR_I64,.blocks=&blocks[3],.block_count=1,
            .instructions=entry,.instruction_count=2,.error_type=XR_XIR_NEVER}};
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirFunctionIdentity identities[4]={{0},{0},{.capture_owner=2,.capture_count=1},{0}};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=3};
    XrXirModule built={.stage=XR_XIR_BUILT,.functions=functions,.function_count=4,
        .declarations=&declarations,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    for(unsigned direct=0;direct<2;++direct) {
        if(direct) {
            caller[1]=(XrXirInstruction){.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={1,1},.immediate=2};
            functions[1].operand_count=2;
        }
        XrXirCellProvenance *proof=NULL;
        CHECK(xr_xir_compile_cell_provenance_verified(suite_context,&built,&proof,NULL)==XR_XIR_OK && proof);
        CHECK(xr_xir_cell_provenance_role(proof,2,0)==XR_XIR_CELL_PROOF_SCOPED_CAPTURE);
        CHECK(xr_xir_cell_provenance_origin(proof,2,0)==XR_XIR_CELL_ORIGIN_SCOPED);
        XrXirCellOriginView view={0};
        CHECK(xr_xir_compile_cell_origin_view(suite_context,proof,2,0,&view)==XR_XIR_OK);
        CHECK(!view.intrinsic_mask && view.parameter_count==1 && view.parameters[0]==0 &&
            view.word_count==1 && view.dependencies[0]==UINT64_C(1));
        uint8_t owners[]={XR_XIR_CELL_ACCESS_ROOT};uint32_t access=0;
        CHECK(xr_xir_compile_cell_access(suite_context,proof,&(XrXirCellAccessRequest){2,0,owners,1},&access)==XR_XIR_OK &&
            access==XR_XIR_CELL_ACCESS_ROOT);
        xr_xir_compile_cell_provenance_free(proof);
        XrXirArtifact *checked=NULL,*decoded=NULL;XrXirDiagnostic diagnostic={0};
        nodes[1].flags = XR_XIR_CALLABLE_ROOT_NONE | XR_XIR_CALLABLE_SENDABLE;
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
        CHECK(diagnostic.function==1 && diagnostic.instruction==0 &&
            diagnostic.reason==XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE);
        nodes[1].flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED;
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_OK && checked);
        XrXirCheckedPacket packet={0};
        CHECK(xr_xir_compile_checked_write(checked,&packet,NULL)==XR_XIR_OK);
        CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,NULL)==XR_XIR_OK && decoded);
        xr_xir_compile_artifact_free(decoded);decoded=NULL;
        CheckedPacketFunction wire=packet_function(&packet,1);
        put32(packet.bytes+wire.result,callable);
        put32(packet.bytes+wire.instructions+2*40+8,1);digest_packet(&packet);
        CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&decoded,&diagnostic)==XR_XIR_BAD_TYPE && !decoded);
        CHECK(diagnostic.function==1 && diagnostic.instruction==2);
        xr_xir_compile_checked_packet_free(&packet);
        xr_xir_compile_artifact_free(checked);checked=NULL;
        functions[1].result=callable;caller[2].args[0]=1;
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
        CHECK(diagnostic.function==1 && diagnostic.instruction==2);
        functions[1].result=XR_XIR_I64;caller[2].args[0]=2;
    }
    CHECK(consumer_context_stats(suite_context).held_bytes==baseline.held_bytes);
}
static void nonescape_facts_ownership(void) {
    XrCompileResourceStats baseline=consumer_context_stats(suite_context);
    XrXirType callable=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode signature={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,
        .result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types={.nodes=&signature,.count=1};
    XrXirInstruction ops[]={{.op=XR_XIR_COPY,.type=callable,.args={0}},
        {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={2}}};
    XrXirBlock block={.count=3};
    XrXirFunction body={.name="apply",.name_length=5,.parameters=&callable,.parameter_count=1,
        .result=XR_XIR_I64,.blocks=&block,.block_count=1,.instructions=ops,.instruction_count=3,.error_type=XR_XIR_NEVER};
    XrXirModule built={.stage=XR_XIR_BUILT,.functions=&body,.function_count=1,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    XrXirArtifact *checked=NULL;
    CHECK(xir_fixture_check(suite_context,&built,&checked,NULL)==XR_XIR_OK && checked);
    xr_xir_compile_artifact_free(checked);
    XrHirEscapeFacts *facts=NULL,*second=NULL;
    CHECK(nonescape_fixture_facts(suite_context,&built,&facts)==XR_XIR_OK && facts);
    XirRestrictionView view={0};
    CHECK(xr_hir_escape_facts_view(facts,&view)==XR_XIR_OK && view.function_count==1);
    CHECK(view.functions[0].physical_values==4);
    CHECK(view.formulas[view.functions[0].intrinsic[1]].constant);
    CHECK(!view.formulas[view.functions[0].intrinsic[2]].constant);
    size_t attempts=source_program_compile_attempts;
    CHECK(nonescape_fixture_facts(suite_context,&built,&second)==XR_XIR_OK && second);
    attempts=source_program_compile_attempts-attempts;
    xr_hir_escape_facts_free(second);second=NULL;
    XrCompileResourceStats owned=consumer_context_stats(suite_context);
    for(size_t ordinal=0;ordinal<attempts;++ordinal) {
        source_program_compile_fail_at=source_program_compile_attempts+ordinal;
        source_program_compile_injected=false;
        CHECK(nonescape_fixture_facts(suite_context,&built,&second)==XR_XIR_OUT_OF_MEMORY && !second);
        source_program_compile_fail_at=SIZE_MAX;
        CHECK(source_program_compile_injected && consumer_context_stats(suite_context).held_bytes==owned.held_bytes);
    }
    CHECK(nonescape_fixture_facts(suite_context,&built,&second)==XR_XIR_OK && second);
    xr_hir_escape_facts_free(facts);facts=NULL;
    memset(ops,0xCC,sizeof(ops));memset(&signature,0xCC,sizeof(signature));
    CHECK(xr_hir_escape_facts_view(second,&view)==XR_XIR_OK && view.function_count==1);
    CHECK(view.formulas[view.functions[0].intrinsic[1]].constant);
    bool copied=false;
    for(uint32_t e=0;e<view.functions[0].flow_count;++e) {
        XrXirValueFlow edge=view.functions[0].flows[e];
        copied|=edge.source==0 && edge.target==1;
    }
    CHECK(copied && view.point_count && view.points[0].function==0 && view.points[0].instruction==1);
    xr_hir_escape_facts_free(second);
    CHECK(consumer_context_stats(suite_context).held_bytes==baseline.held_bytes);
}
static void nonescape_observer_ownership(void) {
    XrCompileResourceStats baseline=consumer_context_stats(suite_context);
    XrXirType callable=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode signature={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_UNIT};
    XrXirTypes types={.nodes=&signature,.count=1};
    XrXirInstruction ret={.op=XR_XIR_RETURN,.type=XR_XIR_UNIT};
    XrXirInstruction ops[]={{.op=XR_XIR_CALL,.type=XR_XIR_UNIT,.args={0,1},.immediate=1},ret};
    XrXirBlock leaf={.count=1},block={.count=2};
    uint32_t argument=0;
    XrXirFunction functions[]={
        {.name="root",.name_length=4,.result=XR_XIR_UNIT,.blocks=&leaf,.block_count=1,
            .instructions=&ret,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="capture",.name_length=7,.parameters=&callable,.parameter_count=1,.result=XR_XIR_UNIT,
            .blocks=&leaf,.block_count=1,.instructions=&ret,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="forward",.name_length=7,.parameters=&callable,.parameter_count=1,.result=XR_XIR_UNIT,
            .blocks=&block,.block_count=1,.instructions=ops,.instruction_count=2,
            .operands=&argument,.operand_count=1,.error_type=XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[]={{0},{.capture_owner=1,.capture_count=1},{.capture_owner=1}};
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities};
    XrXirModule module={.stage=XR_XIR_BUILT,.functions=functions,.function_count=3,
        .declarations=&declarations,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    const char *name="callback";
    XrHirEscapeDeclaration names[]={{0},{.captures=1},{.names=&name,.count=1}};
    XrHirEscapeBuilder *builder=NULL;
    size_t attempts=source_program_compile_attempts;
    CHECK(xr_hir_escape_builder_new(suite_context,&module,names,NULL,&builder)==XR_XIR_OK && builder);
    attempts=source_program_compile_attempts-attempts;
    /* The descriptor itself can retire before the independent inventory. */
    declarations.functions=NULL;
    CHECK(xr_hir_escape_builder_observe(builder,2,1,&ops[1])==XR_XIR_BAD_STRUCTURE);
    CHECK(xr_hir_escape_builder_observe(builder,2,0,&ops[0])==XR_XIR_OK);
    CHECK(xr_hir_escape_builder_observe(builder,2,0,&ops[0])==XR_XIR_BAD_STRUCTURE);
    CHECK(xr_hir_escape_builder_observe(builder,2,1,&ops[1])==XR_XIR_OK);
    xr_hir_escape_builder_free(builder);builder=NULL;
    declarations.functions=identities;
    for(size_t ordinal=0;ordinal<attempts;++ordinal) {
        source_program_compile_fail_at=source_program_compile_attempts+ordinal;
        source_program_compile_injected=false;
        CHECK(xr_hir_escape_builder_new(suite_context,&module,names,NULL,&builder)==XR_XIR_OUT_OF_MEMORY && !builder);
        source_program_compile_fail_at=SIZE_MAX;
        CHECK(source_program_compile_injected && consumer_context_stats(suite_context).held_bytes==baseline.held_bytes);
    }
    CHECK(consumer_context_stats(suite_context).held_bytes==baseline.held_bytes);
}
static void nonescape_c_callback_contract(void) {
    XrXirType callback=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode signature={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
        .flags=XR_XIR_CALLABLE_ROOT_NONE|XR_XIR_CALLABLE_NO_SUSPEND|XR_XIR_CALLABLE_C_ABI};
    XrXirTypes types={.nodes=&signature,.count=1};
    XrXirCallableParameter parameter={callback,XR_PARAM_READ,0};
    CHECK(xr_xir_callable_parameter_storage_valid(&types,&parameter));
    parameter.escaping=1;
    CHECK(!xr_xir_callable_parameter_storage_valid(&types,&parameter));
    XrXirInstruction ret={.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={0}};
    XrXirBlock block={.count=1};
    XrXirFunction body={.name="preserve",.name_length=8,.parameters=&callback,.parameter_count=1,
        .result=callback,.blocks=&block,.block_count=1,.instructions=&ret,.instruction_count=1,.error_type=XR_XIR_NEVER};
    XrXirModule module={.stage=XR_XIR_BUILT,.functions=&body,.function_count=1,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    XrXirArtifact *checked=NULL;
    CHECK(xir_fixture_check(suite_context,&module,&checked,NULL)==XR_XIR_OK && checked);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    uint32_t ordinal=0;
    body.escaping_parameter_count=1;body.escaping_parameters=&ordinal;
    CHECK(xir_fixture_check(suite_context,&module,&checked,NULL)==XR_XIR_BAD_TYPE && !checked);
}
static void nonescape_capture_calls(void) {
    XrXirType callable=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode signature={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,
        .result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types={.nodes=&signature,.count=1};
    XrXirInstruction ret={.op=XR_XIR_RETURN,.type=XR_XIR_UNIT};
    XrXirInstruction entry[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},
        {.op=XR_XIR_RETURN,.type=XR_XIR_UNIT,.args={0}}};
    XrXirInstruction direct[]={{.op=XR_XIR_CALL,.type=callable,.args={0,1},.immediate=1},ret};
    XrXirInstruction invoke[]={
        {.op=XR_XIR_INVOKE,.type=callable,.args={0,1},.targets={1,2},.immediate=1},
        {.op=XR_XIR_INVOKE_RESULT,.type=callable,.immediate=0},ret,
        {.op=XR_XIR_INVOKE_ERROR,.type=XR_XIR_ERROR,.immediate=0},ret};
    XrXirBlock leaf={.count=1},block={.count=2},edges[]={{.count=1},{.first=1,.count=2},{.first=3,.count=2}};
    uint32_t argument=0,escaping=0;
    XrXirFunction functions[]={
        {.name="root",.name_length=4,.result=XR_XIR_UNIT,.blocks=&leaf,.block_count=1,
            .instructions=&ret,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="capture",.name_length=7,.parameters=&callable,.parameter_count=1,.result=callable,
            .blocks=&leaf,.block_count=1,.instructions=&ret,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="forward",.name_length=7,.parameters=&callable,.parameter_count=1,.result=XR_XIR_UNIT,
            .operands=&argument,.operand_count=1,.error_type=XR_XIR_NEVER,.escaping_parameters=&escaping},
        {.name="entry",.name_length=5,.result=XR_XIR_I64,.blocks=&block,.block_count=1,
            .instructions=entry,.instruction_count=2,.error_type=XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[]={{0},{.capture_owner=1,.capture_count=1},{.capture_owner=1},{0}};
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=3};
    XrXirModule built={.stage=XR_XIR_BUILT,.functions=functions,.function_count=4,
        .declarations=&declarations,.types=&types,.linkage_kind=XR_XIR_PROGRAM};
    for(unsigned protocol=0;protocol<2;++protocol) {
        functions[2].instructions=protocol?invoke:direct;functions[2].instruction_count=protocol?5:2;
        functions[2].blocks=protocol?edges:&block;functions[2].block_count=protocol?3:1;
        functions[2].escaping_parameter_count=1;functions[2].escaping_parameters=&escaping;
        XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_OK && checked);
        xr_xir_compile_artifact_free(checked);checked=NULL;
        functions[2].escaping_parameter_count=0;functions[2].escaping_parameters=NULL;
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
        CHECK(diagnostic.function==1 && diagnostic.instruction==0);
    }
    XrXirInstruction target[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},ret};
    target[1].args[0]=1;
    functions[1].result=XR_XIR_I64;functions[1].instructions=target;functions[1].instruction_count=2;
    functions[1].blocks=&block;identities[1]=(XrXirFunctionIdentity){0};
    functions[2].instructions=direct;functions[2].instruction_count=2;functions[2].blocks=&block;functions[2].block_count=1;
    direct[0]=(XrXirInstruction){.op=XR_XIR_FUNCTION_REF,.type=callable,.args={0,1},.immediate=1};
    XrXirType generic=XR_XIR_TYPE_PARAMETER_BASE;XrXirConstraint constraint={0};
    XrXirGeneric generics[]={{0},{.constraints=&constraint,.parameter_count=1},{.arguments=&callable,.argument_count=1},{0}};
    for(unsigned stored=0;stored<2;++stored) {
        built.generics=stored?generics:NULL;
        functions[1].parameters=stored?&generic:&callable;
        functions[1].escaping_parameter_count=stored?0:1;functions[1].escaping_parameters=stored?NULL:&escaping;
        direct[0].type_arguments[1]=stored;
        functions[2].escaping_parameter_count=1;functions[2].escaping_parameters=&escaping;
        XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_OK && checked);
        xr_xir_compile_artifact_free(checked);checked=NULL;
        functions[2].escaping_parameter_count=0;functions[2].escaping_parameters=NULL;
        CHECK(xir_fixture_check(suite_context,&built,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
        CHECK(diagnostic.function==2 && diagnostic.instruction==0);
    }
}
#include "xir_cell_checked_cases.h"
static void constructed_contracts(void) {
    XrXirArtifact *checked = constructed_fixture(suite_context), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0}, second = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    CHECK(xr_xir_target_is_host(xr_xir_compile_artifact_target(decoded)));
    CHECK(xr_xir_compile_checked_write(decoded, &second, NULL) == XR_XIR_OK);
    CHECK(packet.length == second.length && !memcmp(packet.bytes,second.bytes,packet.length));
    xr_xir_compile_checked_packet_free(&second);
    const uint32_t cell[]={XR_XIR_TYPE_CELL,0,265};
    size_t cell_offset=packet_find_fields(&packet,cell,sizeof(cell)/sizeof(*cell));
    put32(packet.bytes+cell_offset,4); digest_packet(&packet);
    rejected(packet.bytes,packet.length);
    put32(packet.bytes+cell_offset,XR_XIR_TYPE_CELL);
    put32(packet.bytes+cell_offset+8,267); digest_packet(&packet);
    rejected(packet.bytes,packet.length);
    put32(packet.bytes+cell_offset+8,265);digest_packet(&packet);
    XrXirArtifact *neighbor=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context,packet.bytes,packet.length,&neighbor,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(neighbor);neighbor=NULL;
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    CHECK(!module->generics && module->function_count == 3 && module->types->count == 8);
    XrXirType first = module->functions[1].parameters[0], second_type = module->functions[2].parameters[0];
    CHECK(first != second_type);
    CHECK(xr_xir_array_element(module->types,xr_xir_array_element(module->types,first)) == XR_XIR_I64);
    CHECK(xr_xir_array_element(module->types,xr_xir_array_element(module->types,second_type)) == XR_XIR_STRING);
    for (uint32_t n = 0; n < module->types->count; ++n) CHECK(!module->types->nodes[n].parameter_span);
    CHECK(module->functions[1].parameters[1] != module->functions[2].parameters[1]);
    XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL;
    CHECK(xr_xir_compile_artifact_module(lowered)->functions[1].instructions[0].op == XR_XIR_OWNED_RETAIN);
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);lowered=NULL;
}
#include "xir_array_checked_cases.h"

#include "xir_nominal_checked_fixture.h"
static void nominal_packet_cases(void) {
    for (unsigned arrays = 0; arrays < 4; ++arrays) {
        XrXirArtifact *source = nominal_checked_fixture(suite_context, arrays), *decoded = NULL, *specialized = NULL;
        XrXirCheckedPacket packet = {0}, again = {0};
        CHECK(xr_xir_compile_checked_write(source, &packet, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_checked_write(decoded, &again, NULL) == XR_XIR_OK);
        CHECK(packet.length == again.length && !memcmp(packet.bytes, again.bytes, packet.length));
        CHECK(xr_xir_compile_specialize(decoded, &specialized, NULL, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_artifact_module(specialized)->types->nominals->count == 2);
        if (arrays == 2) {
            const XrXirTypes *types = xr_xir_compile_artifact_module(specialized)->types;
            CHECK(types->count == 5 && xr_xir_type_is_atomic(types, (XrXirType)259) &&
                xr_xir_type_is_cell(types,(XrXirType)260) && xr_xir_cell_element(types,(XrXirType)260)==XR_XIR_STRING && xr_xir_atomic_element(types, (XrXirType)259) == XR_XIR_I64 && types->nodes[0].nominal.arguments[0] == XR_XIR_I64 &&
                types->nodes[1].nominal.arguments[0] == XR_XIR_STRING && types->nodes[2].nominal.declaration == 1);
            CHECK(types->nodes[0].nominal.arguments != xr_xir_compile_artifact_module(decoded)->types->nodes[0].nominal.arguments);
        }
        if (arrays >= 2) {
            const XrXirTypes *types = xr_xir_compile_artifact_module(specialized)->types;
            uint32_t first = arrays == 3 ? 1 : 0;
            CHECK(types->count == (arrays == 3 ? 8u : 5u));
            CHECK(types->nodes[first].nominal.field_count == 2);
            CHECK(types->nodes[first].nominal.fields[1] == XR_XIR_STRING);
            CHECK(types->nodes[first].nominal.fields[0] == types->nodes[first + 2].nominal.fields[0]);
            CHECK(types->nodes[first].nominal.fields[0] != types->nodes[first + 1].nominal.fields[0]);
            if (arrays == 3) {
                CHECK(xr_xir_array_element(types, types->nodes[first].nominal.fields[0]) == XR_XIR_I64);
                CHECK(xr_xir_array_element(types, types->nodes[first + 1].nominal.fields[0]) == XR_XIR_STRING);
            } else CHECK(types->nodes[first].nominal.fields[0] == XR_XIR_I64);
            XrXirCheckedPacket closed_packet = {0}; XrXirArtifact *closed_read = NULL;
            CHECK(xr_xir_compile_checked_write(specialized, &closed_packet, NULL) == XR_XIR_OK);
            CHECK(xr_xir_compile_checked_read(suite_context, closed_packet.bytes, closed_packet.length, &closed_read, NULL) == XR_XIR_OK);
            uint8_t field_wire[32] = {4, 0, 0, 0};
            put32(field_wire + 12, 1); put32(field_wire + 16, XR_XIR_I64); put32(field_wire + 20, 2);
            put32(field_wire + 24, arrays == 3 ? XR_XIR_CONSTRUCTED_TYPE_BASE + 6 : XR_XIR_I64);
            put32(field_wire + 28, XR_XIR_STRING);
            size_t field_offset = 0; unsigned field_matches = 0;
            for (size_t i = 64; i + sizeof(field_wire) <= closed_packet.length; ++i)
                if (!memcmp(closed_packet.bytes + i, field_wire, sizeof(field_wire))) { field_offset = i; ++field_matches; }
            CHECK(field_matches == 1);
            put32(closed_packet.bytes + field_offset + 24, XR_XIR_BOOL); digest_packet(&closed_packet);
            rejected(closed_packet.bytes, closed_packet.length);
            put32(closed_packet.bytes + field_offset + 24, wire32(field_wire + 24)); digest_packet(&closed_packet);
            XrXirArtifact *repeated = NULL; XrXirCheckedPacket repeated_packet = {0};
            CHECK(xr_xir_compile_specialize(closed_read, &repeated, NULL, NULL) == XR_XIR_OK);
            CHECK(xr_xir_compile_checked_write(repeated, &repeated_packet, NULL) == XR_XIR_OK);
            CHECK(repeated_packet.length == closed_packet.length &&
                !memcmp(repeated_packet.bytes, closed_packet.bytes, closed_packet.length));
            xr_xir_compile_artifact_free(repeated);repeated=NULL; xr_xir_compile_checked_packet_free(&repeated_packet);
            xr_xir_compile_checked_packet_free(&closed_packet);
            XrXirType *fields = (XrXirType *) types->nodes[first].nominal.fields;
            XrXirType saved_field = fields[0]; fields[0] = XR_XIR_BOOL;
            CHECK(xr_xir_compile_artifact_verify(specialized, NULL) == XR_XIR_BAD_TYPE);
            fields[0] = saved_field;
            xr_xir_compile_artifact_free(specialized); specialized = NULL;
            CHECK(xr_xir_compile_artifact_verify(closed_read, NULL) == XR_XIR_OK);
            xr_xir_compile_artifact_free(closed_read);closed_read=NULL;
        }
        xr_xir_compile_artifact_free(specialized);specialized=NULL;
        if (arrays == 2) {
            uint8_t expected[20] = {4, 0, 0, 0};
            put32(expected + 12, 1); put32(expected + 16, XR_XIR_I64);
            size_t offset = 0; unsigned matches = 0;
            for (size_t i = 64; i + sizeof(expected) <= packet.length; ++i)
                if (!memcmp(packet.bytes + i, expected, sizeof(expected))) { offset = i; ++matches; }
            CHECK(matches == 1);
            const uint32_t attacks[] = {2, UINT32_MAX};
            for (unsigned i = 0; i < 2; ++i) {
                put32(packet.bytes + offset + 8, attacks[i]); digest_packet(&packet); rejected(packet.bytes, packet.length);
            }
            put32(packet.bytes + offset + 8, 0);
            put32(packet.bytes + offset + 16, XR_XIR_TYPE_PARAMETER_BASE);
            digest_packet(&packet); rejected(packet.bytes, packet.length);
            put32(packet.bytes + offset + 16, XR_XIR_UNIT);
            digest_packet(&packet); rejected(packet.bytes, packet.length);
            put32(packet.bytes + offset + 16, XR_XIR_I64); digest_packet(&packet);
        }
        size_t module_offset = 0;
        for (size_t i = 64; i + 5 <= packet.length; ++i)
            if (!memcmp(packet.bytes + i, "alpha", 5)) module_offset = i;
        CHECK(module_offset != 0);
        packet.bytes[module_offset] = 'z'; digest_packet(&packet); rejected(packet.bytes, packet.length);
        packet.bytes[module_offset] = 'a';
        uint8_t label[17]={5,0,0,0,'l','a','b','e','l'};
        put32(label+9,XR_XIR_STRING);put32(label+13,XR_XIR_FIELD_PRIVATE);
        size_t field_offset=0;unsigned field_matches=0;
        for(size_t i=64;i+sizeof(label)<=packet.length;++i) {
            if(!memcmp(packet.bytes+i,label,sizeof(label))){field_offset=i;++field_matches;}
        }
        CHECK(field_matches==2);
        put32(packet.bytes + field_offset + 13, 8); digest_packet(&packet); rejected(packet.bytes, packet.length);
        put32(packet.bytes + field_offset + 13, XR_XIR_FIELD_PRIVATE);
        put32(packet.bytes + field_offset + 9, XR_XIR_TYPE_PARAMETER_BASE + 1);
        digest_packet(&packet); rejected(packet.bytes, packet.length);
        put32(packet.bytes + field_offset + 9, XR_XIR_STRING);
        digest_packet(&packet);
        boundaries(&packet);
        xr_xir_compile_artifact_free(source);source=NULL;
        memset(packet.bytes, 0xCC, packet.length); xr_xir_compile_checked_packet_free(&packet);
        xr_xir_compile_checked_packet_free(&again);
        CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK);
        const XrXirNominalDeclaration *d = xr_xir_compile_artifact_module(decoded)->types->nominals->declarations;
        CHECK(d[0].module.bytes[d[0].module.length] == 0 && d[0].fields[0].name.bytes[5] == 0);
        CHECK(!memcmp(d[0].fields[0].name.bytes, "value", 5));
        xr_xir_compile_artifact_free(decoded);decoded=NULL;
    }
}

static void deep_nominal_fields(void) {
    enum { DEPTH = 160 };
    XrXirArtifact *base = nominal_checked_fixture(suite_context, 3), *checked = NULL, *closed = NULL;
    XrXirModule built = *xr_xir_compile_artifact_module(base); built.stage = XR_XIR_BUILT;
    XrXirTypeNode nodes[DEPTH + 3];
    for (uint32_t i = 0; i < DEPTH; ++i)
        nodes[i] = (XrXirTypeNode) {XR_XIR_TYPE_ARRAY,
            (XrXirType) (i ? XR_XIR_CONSTRUCTED_TYPE_BASE + i - 1 : XR_XIR_TYPE_PARAMETER_BASE),
            NULL, 0, XR_XIR_UNIT, 0, 1, {0}};
    for (uint32_t i = 0; i < 3; ++i) nodes[DEPTH + i] = built.types->nodes[1 + i];
    XrXirNominalDeclaration declarations[2]; XrXirNominalField fields[2][2];
    memcpy(declarations, built.types->nominals->declarations, sizeof(declarations));
    for (uint32_t i = 0; i < 2; ++i) {
        memcpy(fields[i], declarations[i].fields, sizeof(fields[i]));
        fields[i][0].type = (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + DEPTH - 1);
        declarations[i].fields = fields[i];
    }
    XrXirNominalTable table = {declarations, 2, NULL};
    XrXirTypes types = {nodes, DEPTH + 3, &table, NULL}; built.types = &types;
    CheckedAtomicPool atomic_pool;checked_atomic_pool(&built,&atomic_pool);
    XrXirCompileContext deep=consumer_context_default();
    CHECK(xir_fixture_check(&deep, &built, &checked, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(base);base=NULL; memset(nodes, 0xCC, sizeof(nodes)); memset(fields, 0xCC, sizeof(fields));
    CHECK(xr_xir_compile_artifact_verify(checked,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(checked,&closed,NULL, NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    const XrXirTypes *result = xr_xir_compile_artifact_module(closed)->types;
    CHECK(result->count == DEPTH * 3 + 5 &&
        xr_xir_type_is_cell(result,(XrXirType)(256+DEPTH+4)) &&
        xr_xir_cell_element(result,(XrXirType)(256+DEPTH+4))==XR_XIR_STRING && xr_xir_type_is_atomic(result, (XrXirType)(256 + DEPTH + 3)) && xr_xir_atomic_element(result, (XrXirType)(256 + DEPTH + 3)) == XR_XIR_I64);
    for (uint32_t n = 0; n < 3; ++n) {
        const XrXirNominalType *instance = &result->nodes[DEPTH + n].nominal;
        CHECK(instance->field_count == 2 && instance->fields[1] == XR_XIR_STRING);
        XrXirType field = instance->fields[0];
        for (uint32_t i = 0; i < DEPTH; ++i) {
            CHECK(xr_xir_type_is_array(result, field) && !xr_xir_type_span(result, field));
            field = xr_xir_array_element(result, field);
        }
        CHECK(field == (n == 1 ? XR_XIR_STRING : XR_XIR_I64));
    }
    CHECK(result->nodes[DEPTH].nominal.fields[0] == result->nodes[DEPTH + 2].nominal.fields[0]);
    CHECK(xr_xir_compile_artifact_verify(closed, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL;
}

#include "xir_nominal_chain_fixture.h"
static void nominal_storage_layout(void) {
    XrXirArtifact *checked = nominal_chain_fixture(suite_context, 2, 2), *closed = NULL, *lowered = NULL;
    XrXirNominalDeclaration *d = (XrXirNominalDeclaration *) xr_xir_compile_artifact_module(checked)->types->nominals->declarations;
    ((XrXirNominalField *) d[0].fields)[0].type = XR_XIR_BOOL;
    ((XrXirNominalField *) d[1].fields)[1].type = XR_XIR_I32;
    XrXirTarget target = XR_XIR_HOST_TARGET;
    XrXirLayout layout = {0}; uint32_t offsets[2] = {99, 99};
    XrXirCompileContext budget = consumer_context_default(), original = budget;
    CHECK(xr_xir_compile_nominal_layout(&budget, xr_xir_compile_artifact_module(checked)->types, (XrXirType)256, &target, &layout, offsets, 2) == XR_XIR_BAD_LAYOUT);
    CHECK(!layout.size && !layout.alignment && offsets[0] == 99 && !memcmp(&budget, &original, sizeof(budget)));
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    for (unsigned mode = 0; mode < 2; ++mode) {
        const XrXirTypes *types = xr_xir_compile_artifact_module(mode ? lowered : closed)->types;
        budget = original;
        CHECK(xr_xir_compile_nominal_layout(&budget, types, (XrXirType)256, &target, &layout, offsets, 2) == XR_XIR_OK);
        CHECK(layout.size == 24 && layout.alignment == 8 && offsets[0] == 0 && offsets[1] == 8);
        budget = original;
        CHECK(xr_xir_compile_nominal_layout(&budget, types, (XrXirType)257, &target, &layout, offsets, 2) == XR_XIR_OK);
        CHECK(layout.size == 16 && layout.alignment == 8 && offsets[0] == 0 && offsets[1] == 8);
        target.abi_version--;
        CHECK(xr_xir_compile_nominal_layout(&budget, types, (XrXirType)256, &target, &layout, offsets, 2) == XR_XIR_BAD_LAYOUT);
        target.abi_version++;
    }
    xr_xir_compile_artifact_free(closed);closed=NULL; xr_xir_compile_artifact_free(lowered);lowered=NULL;
    checked = nominal_chain_fixture(suite_context, 160, 2); closed = NULL;
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL; budget = original; layout=(XrXirLayout){0};offsets[0] = offsets[1] = 99;
    CHECK(xr_xir_compile_nominal_layout(&budget, xr_xir_compile_artifact_module(closed)->types, (XrXirType)256, &target, &layout, offsets, 2) == XR_XIR_BAD_LAYOUT);
    CHECK(!layout.size && !layout.alignment && offsets[0] == 99 && offsets[1] == 99 &&
        !memcmp(&budget, &original, sizeof(budget)));
    xr_xir_compile_artifact_free(closed);closed=NULL;
    checked = nominal_chain_fixture(suite_context, 160, 1); closed = NULL;
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL; budget = original;
    CHECK(xr_xir_compile_nominal_layout(&budget, xr_xir_compile_artifact_module(closed)->types, (XrXirType)256, &target, &layout, offsets, 1) == XR_XIR_OK);
    CHECK(layout.size == 8 && layout.alignment == 8 && offsets[0] == 0);
    xr_xir_compile_artifact_free(closed);closed=NULL;
    NominalIdentityFixture empty; nominal_identity_fixture(&empty);
    empty.identities[0].fields = NULL; empty.identities[0].field_count = 0;
    XrXirTypeNode node = {XR_XIR_TYPE_NOMINAL, XR_XIR_UNIT, NULL, 0, XR_XIR_UNIT, 0, 0, {0}};
    XrXirTypes types = {&node, 1, &empty.table, NULL}; budget = original;
    CHECK(xr_xir_compile_nominal_layout(&budget, &types, (XrXirType)256, &target, &layout, NULL, 0) == XR_XIR_OK);
    CHECK(!layout.size && layout.alignment == 1);
}
static void nominal_field_graph(void) {
    XrXirArtifact *checked = nominal_chain_fixture(suite_context, 160, 2), *closed = NULL, *lowered = NULL;
    XrXirNominalDeclaration *declarations = (XrXirNominalDeclaration *) xr_xir_compile_artifact_module(checked)->types->nominals->declarations;
    XrXirNominalField *last = (XrXirNominalField *) declarations[159].fields;
    last[0].type = (XrXirType) XR_XIR_CONSTRUCTED_TYPE_BASE;
    CHECK(xr_xir_compile_artifact_verify(checked, NULL) == XR_XIR_BAD_TYPE);
#if XR_XIR_PARANOID
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_BAD_TYPE && !closed);
#endif
    last[0].type = (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + 159);
    CHECK(xr_xir_compile_artifact_verify(checked, NULL) == XR_XIR_BAD_TYPE);
    last[0].type = XR_XIR_STRING;
    const XrXirLiteral original = declarations[159].module;
    declarations[159].module = (XrXirLiteral) {"beta", 4};
    CHECK(xr_xir_compile_artifact_verify(checked, NULL) == XR_XIR_BAD_TYPE);
    declarations[159].exported = 1;
    /* Export alone cannot supply the declaring module's missing import edge. */
    CHECK(xr_xir_compile_artifact_verify(checked, NULL) == XR_XIR_BAD_TYPE);
    declarations[159].module = original; declarations[159].exported = 0;
    CHECK(xr_xir_compile_specialize(checked, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL;
    XrXirTypes *types = (XrXirTypes *) xr_xir_compile_artifact_module(lowered)->types;
    CHECK(types->count == 162 && xr_xir_type_is_cell(types,(XrXirType)417) &&
        xr_xir_cell_element(types,(XrXirType)417)==XR_XIR_STRING && xr_xir_type_is_atomic(types, (XrXirType)416) && xr_xir_atomic_element(types, (XrXirType)416) == XR_XIR_I64 && types->nodes[0].nominal.fields[0] == (XrXirType)257);
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_OK);
    XrXirType *end = (XrXirType *) types->nodes[159].nominal.fields;
    end[0] = (XrXirType)256;
    CHECK(xr_xir_compile_artifact_verify(lowered, NULL) == XR_XIR_BAD_TYPE);
    end[0] = XR_XIR_STRING;
    xr_xir_compile_artifact_free(lowered);lowered=NULL;
}
static void nominal_projection_cases(void) {
    for (unsigned mode = 0; mode < 4; ++mode) {
        XrXirArtifact *lowered = nominal_lowered_fixture(suite_context, mode), *rejected_artifact = NULL;
        const XrXirModule *module = xr_xir_compile_artifact_module(lowered);
        const XrXirTypes *types = module->types;
        CHECK(types && types->nominals && !types->nominals->declarations && types->nominals->identities);
        CHECK(types->count == (mode == 3 ? 7u : mode == 2 ? 5u : 2u));
        XrXirType cell=(XrXirType)(mode>=2 ? 260 : 257);
        CHECK(xr_xir_type_is_cell(types,cell) && xr_xir_cell_element(types,cell)==XR_XIR_STRING);
        CHECK(types->nominals->identities[0].arity == 1 && types->nominals->identities[0].field_count == 2);
        if (mode >= 2) {
            CHECK(types->nodes[0].nominal.fields[0] == (mode == 3 ? (XrXirType)261 : XR_XIR_I64));
            CHECK(types->nodes[1].nominal.fields[0] == (mode == 3 ? (XrXirType)262 : XR_XIR_STRING));
        }
        for (uint32_t i = 0; i < types->count; ++i) CHECK(!types->nodes[i].parameter_span);
        XrXirModule forged = *module; forged.stage = XR_XIR_CHECKED;
        CHECK(xir_fixture_recheck(suite_context, &forged, &rejected_artifact, NULL) == XR_XIR_BAD_STAGE && !rejected_artifact);
        XrXirTypes *copy = NULL;
        CHECK(xr_xir_compile_types_clone(suite_context, types, NULL, &copy) == XR_XIR_OK);
        xr_xir_compile_artifact_free(lowered);lowered=NULL;
        XrXirCompileContext budget = consumer_context_default();
        CHECK(xr_xir_compile_types_structure_verify(&budget, copy) == XR_XIR_OK);
        CHECK(!memcmp(copy->nominals->identities[0].module.bytes, "alpha", 5));
        xr_xir_compile_types_free(copy);
    }
    XrXirArtifact *checked = nominal_checked_fixture(suite_context, 3), *lowered = NULL;
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(checked, &target, NULL, &lowered, NULL) == XR_XIR_BAD_STAGE && !lowered);
    xr_xir_compile_artifact_free(checked);checked=NULL;
}

static XrXirType nominal_authority_instance(const XrXirModule *module) {
    XrXirType result=XR_XIR_UNIT;
    for(uint32_t t=0;t<module->types->count;++t) {
        const XrXirTypeNode *node=&module->types->nodes[t];
        if(node->kind!=XR_XIR_TYPE_NOMINAL || node->nominal.declaration!=0 ||
            node->nominal.argument_count!=1 || node->nominal.arguments[0]!=XR_XIR_I64)continue;
        CHECK(result==XR_XIR_UNIT);result=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t);
    }
    CHECK(result!=XR_XIR_UNIT);return result;
}
static bool cancel_import_search(const void *context) {
    unsigned *polls = (unsigned *)context;
    return ++*polls == 2;
}
static void imported_result_authority(const XrXirCompileContext *context, const XrXirModule *checked,
    XrXirType pair) {
    XirResultAccess search = {.remaining=1000};
    uint32_t imported[] = {1, 2};
    XrXirSourceModule modules[] = {
        {.name="consumer",.name_length=8,.dependencies=imported,.dependency_count=1,.initializer=0},
        {.name="bridge",.name_length=6,.dependencies=imported+1,.dependency_count=1,.initializer=1},
        {.name="alpha",.name_length=5,.initializer=2}
    };
    XrXirFunctionIdentity ids[] = {{.module=0},{.module=1},{.module=2},{.module=1,.exported=1}};
    XrXirFunction bodies[4] = {{0}};
    bodies[3].result = pair;
    XrXirDeclarations declarations = {.modules=modules,.module_count=3,.functions=ids,.entry_function=0};
    XrXirModule module = {.function_count=4,.functions=bodies,.declarations=&declarations,.types=checked->types};
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_TYPE,&search)==XR_XIR_OK);
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_OK);
    CHECK(xir_nominal_result_access(context,&module,0,pair,1,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_TYPE);
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_WRITE,&search)==XR_XIR_BAD_TYPE);
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_CONSTRUCT,&search)==XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ)==XR_XIR_BAD_TYPE);
    XirResultAccess exhausted = {.remaining=5};
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&exhausted)==XR_XIR_BUDGET);
    CHECK(!exhausted.remaining);
    XrCompileRequestControl expired = {0};
    XrCompileRequestOptions options = {.deadline_mode=XR_COMPILE_DEADLINE_AFTER};
    CHECK(xr_compile_request_control_init(&options,&expired)==XR_COMPILE_RESOURCE_OK);
    XirResultAccess interrupted = {.control=&expired,.remaining=100};
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&interrupted)==XR_XIR_DEADLINE);
    CHECK(interrupted.remaining==100);
    unsigned polls = 0;
    XrCompileRequestControl cancel = {0};
    options = (XrCompileRequestOptions){.cancel_poll=cancel_import_search,.cancel_context=&polls};
    CHECK(xr_compile_request_control_init(&options,&cancel)==XR_COMPILE_RESOURCE_OK);
    XirResultAccess bounded = {.control=&cancel,.remaining=1000};
    XrXirFunctionIdentity many_ids[100] = {{0}};
    XrXirFunction many_bodies[100] = {{0}};
    XrXirDeclarations many_declarations = declarations;
    many_declarations.functions = many_ids;
    XrXirModule many = module;
    many.declarations = &many_declarations;
    many.functions = many_bodies;
    many.function_count = 100;
    CHECK(xir_nominal_result_access(context,&many,0,pair,0,XR_XIR_NOMINAL_READ,&bounded)==XR_XIR_CANCELLED);
    CHECK(polls==2 && bounded.remaining==936);
    ids[0].module = 3;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_STRUCTURE);
    ids[0].module = 0;
    declarations.functions = NULL;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_STRUCTURE);
    declarations.functions = ids;
    bodies[3].result = XR_XIR_STRING;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_TYPE,&search)==XR_XIR_BAD_TYPE);
    bodies[3].result = pair;
    ids[3].exported = 0;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_TYPE);
    ids[3].exported = 1;
    modules[1].dependency_count = 0;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_TYPE);
    modules[1].dependency_count = 1;
    modules[0].dependency_count = 0;
    CHECK(xir_nominal_result_access(context,&module,0,pair,0,XR_XIR_NOMINAL_READ,&search)==XR_XIR_BAD_TYPE);
}

static void nominal_member_authority(void) {
    XrXirArtifact *checked = nominal_checked_fixture(suite_context, 3), *decoded = NULL, *closed = NULL, *lowered = NULL;
    const XrXirModule *module = xr_xir_compile_artifact_module(checked);
    XrXirType instance=nominal_authority_instance(module);
    XrXirFunctionIdentity *ids = (XrXirFunctionIdentity *) module->declarations->functions;
    XrXirCompileContext access=consumer_context_default();
    imported_result_authority(&access,module,instance);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, XR_XIR_UNIT, 0, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, XR_XIR_I64, 0, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, (XrXirType)65535, 0, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 7, instance, 0, XR_XIR_NOMINAL_TYPE) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 5, instance, 0, XR_XIR_NOMINAL_TYPE) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 7, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 3, instance, 0, XR_XIR_NOMINAL_READ) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 5, instance, 0, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 0, XR_XIR_NOMINAL_CONSTRUCT) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 7, instance, 0, XR_XIR_NOMINAL_CONSTRUCT) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 1, XR_XIR_NOMINAL_WRITE) == XR_XIR_BAD_TYPE);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 0, XR_XIR_NOMINAL_WRITE) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 2, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_STRUCTURE);
    XrXirNominalDeclaration *d = (XrXirNominalDeclaration *) module->types->nominals->declarations;
    d[0].exported = 0;
    CHECK(xr_xir_compile_nominal_access(&access, module, 3, instance, 0, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    d[0].exported = 1;
    XrXirNominalField *fields = (XrXirNominalField *) d[0].fields;
    fields[1].flags = XR_XIR_FIELD_PROTECTED;
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 7, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    fields[1].flags = XR_XIR_FIELD_PRIVATE;
    const uint32_t invalid_functions[] = {7, 5, 2, 3};
    for (unsigned i = 0; i < 4; ++i) {
        ids[invalid_functions[i]].nominal_owner = i ? 1 : 3;
        CHECK(xr_xir_compile_artifact_verify(checked, NULL) == XR_XIR_BAD_STRUCTURE);
        ids[invalid_functions[i]].nominal_owner = 0;
    }
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);closed=NULL; module = xr_xir_compile_artifact_module(lowered); access=consumer_context_default();
    instance=nominal_authority_instance(module);
    CHECK(module->declarations->functions[4].nominal_owner == 1);
    CHECK(xr_xir_compile_nominal_access(&access, module, 4, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_OK);
    CHECK(xr_xir_compile_nominal_access(&access, module, 7, instance, 1, XR_XIR_NOMINAL_READ) == XR_XIR_BAD_TYPE);
    xr_xir_compile_artifact_free(lowered);lowered=NULL;
}
static void uninitialized_packet(void) {
    const XrXirType parameter = XR_XIR_I64;
    const XrXirInstruction ops[] = {
        {XR_XIR_LOCAL_UNINIT, XR_XIR_I64, {0}, {0}, 0, {0}},
        {XR_XIR_LOCAL_WRITE, XR_XIR_UNIT, {1, 0}, {0}, 0, {0}},
        {XR_XIR_LOCAL_READ, XR_XIR_I64, {1}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {3}, {0}, 0, {0}}
    };
    const XrXirBlock block = {.count=4};
    const XrXirFunction function = {"u", 1, &parameter, 1, XR_XIR_I64, &block, 1, ops, 4, NULL, 0,.error_type=XR_XIR_NEVER};
    const XrXirModule built = {XR_XIR_BUILT, &function, 1, NULL, NULL, NULL, NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL, *decoded = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    CheckedPacketFunction row=packet_function(&packet,0);
    CHECK(row.instruction_count==4);
    const size_t instruction=row.instructions;
    CHECK(packet32(&packet,instruction)==XR_XIR_LOCAL_UNINIT && packet32(&packet,instruction+40)==XR_XIR_LOCAL_WRITE);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    uint8_t *original=xr_malloc(packet.length);CHECK(original);memcpy(original,packet.bytes,packet.length);
    /* A second write is valid for mutable storage, but not initialize-once. */
    put32(packet.bytes+instruction+80,XR_XIR_LOCAL_WRITE);put32(packet.bytes+instruction+84,XR_XIR_UNIT);
    put32(packet.bytes+instruction+92,0);put32(packet.bytes+instruction+128,0);digest_packet(&packet);
    decoded = NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded); decoded = NULL;
    put32(packet.bytes+instruction+24,1);digest_packet(&packet);
    XrXirDiagnostic diagnostic = {0};
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, &diagnostic) == XR_XIR_BAD_VALUE && !decoded);
    CHECK(diagnostic.status == XR_XIR_BAD_VALUE && diagnostic.reason == XR_XIR_DIAGNOSTIC_READONLY_WRITE &&
        diagnostic.function == 0 && diagnostic.block == 0 && diagnostic.instruction == 2);
    memcpy(packet.bytes,original,packet.length);
    /* Repairing the digest must not hide removal of the initializing write. */
    put32(packet.bytes+instruction+40,XR_XIR_SUSPEND);put32(packet.bytes+instruction+48,0);
    digest_packet(&packet);
    decoded = NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, &diagnostic) == XR_XIR_BAD_VALUE);
    CHECK(diagnostic.status == XR_XIR_BAD_VALUE && diagnostic.reason == XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ &&
        diagnostic.function == 0 && diagnostic.block == 0 && diagnostic.instruction == 2);
    CHECK(!decoded);
    xr_free(original);xr_xir_compile_checked_packet_free(&packet);
}
static void nominal_callable_components(void) {
    XrXirArtifact *base = nominal_chain_fixture(suite_context, 1, 1), *checked = NULL, *decoded = NULL;
    XrXirModule built = *xr_xir_compile_artifact_module(base); built.stage = XR_XIR_BUILT;
    XrXirCallableParameter parameter = {(XrXirType)256, 0,0};
    XrXirTypeNode nodes[2] = {built.types->nodes[0],
        {XR_XIR_TYPE_CALLABLE, XR_XIR_NEVER, &parameter, 1, (XrXirType)256, XR_XIR_CALLABLE_ROOT_UNRESOLVED, 0, {0}}};
    XrXirTypes types = {nodes, 2, built.types->nominals, NULL}; built.types = &types;
    CheckedAtomicPool atomic_pool;checked_atomic_pool(&built,&atomic_pool);
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL; xr_xir_compile_artifact_free(checked); checked = NULL;
    const uint32_t words[] = {XR_XIR_TYPE_CALLABLE,0,1,256,0,0,256,XR_XIR_NEVER,XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    size_t offset=packet_find_fields(&packet,words,sizeof(words)/sizeof(*words));
    put32(packet.bytes + offset + 24, 257); digest_packet(&packet); rejected(packet.bytes, packet.length);
    xr_xir_compile_checked_packet_free(&packet);
    atomic_pool.nodes[1].result = (XrXirType)257;
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
    atomic_pool.nodes[1].result = (XrXirType)256; atomic_pool.nodes[1].parameter_span = 1;
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
    atomic_pool.nodes[1].parameter_span = 0; parameter.type = XR_XIR_UNIT;
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
    parameter.type = (XrXirType)257;
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
    xr_xir_compile_artifact_free(base);base=NULL;
}
static void string_query_contracts(void) {
    XrXirType parameters[] = {XR_XIR_STRING, XR_XIR_STRING};
    const uint32_t operands[] = {0,1,0,1,0,1};
    XrXirInstruction ops[] = {
        {XR_XIR_STRING_LEN, XR_XIR_I64, {0}, {0}, 0, {0}},
        {XR_XIR_EQ_STRING, XR_XIR_BOOL, {0,1}, {0}, 0, {0}},
        {XR_XIR_NE_STRING, XR_XIR_BOOL, {0,1}, {0}, 0, {0}},
        {XR_XIR_CALL_INTRINSIC, XR_XIR_BOOL, {0,2}, {0}, 1, {0}},
        {XR_XIR_CALL_INTRINSIC, XR_XIR_BOOL, {2,2}, {0}, 2, {0}},
        {XR_XIR_CALL_INTRINSIC, XR_XIR_BOOL, {4,2}, {0}, 3, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {7,0}, {0}, 0, {0}}};
    XrXirBlock block = {.count=7};
    XrXirFunction function = {"queries",7,parameters,2,XR_XIR_BOOL,&block,1,ops,7,operands,6,.error_type=XR_XIR_NEVER};
    XrXirModule built = {XR_XIR_BUILT,&function,1,NULL,NULL,NULL,NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL, *decoded = NULL;
    XrXirDiagnostic diagnostic={0};
    XrXirStatus status=xir_fixture_check(suite_context,&built,&checked,&diagnostic);
    if(status!=XR_XIR_OK) {
        fprintf(stderr,"query fixture status=%u f=%u b=%u i=%u reason=%u\n",
            (unsigned)status,diagnostic.function,diagnostic.block,diagnostic.instruction,(unsigned)diagnostic.reason);
        for(uint32_t id=1;id<=3;++id) {
            const XrNativeIntrinsicDeclaration *call=xr_native_intrinsic_by_id(id);
            fprintf(stderr,"query intrinsic id=%u name=%s parameters=%u admitted=%u\n",id,
                call&&call->member?call->member->name:"absent",call&&call->member?call->member->parameter_count:UINT32_MAX,
                xr_xir_intrinsic(id)!=NULL);
        }
    }
    CHECK(status==XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    for (unsigned i = 0; i < 6; ++i) {
        uint8_t pattern[40] = {0};
        put32(pattern, (uint32_t)ops[i].op); put32(pattern+4,(uint32_t)ops[i].type);
        put32(pattern+8,ops[i].args[0]); put32(pattern+12,ops[i].args[1]);
        put32(pattern+24,(uint32_t)ops[i].immediate);
        put32(pattern+28,(uint32_t)((uint64_t)ops[i].immediate>>32));
        size_t found = 0; unsigned matches = 0;
        for (size_t at = 64; at + sizeof(pattern) <= packet.length; ++at)
            if (!memcmp(packet.bytes+at,pattern,sizeof(pattern))) { found=at; ++matches; }
        CHECK(matches == 1);
        const unsigned offsets[] = {4,8,16,24};
        const uint32_t corrupt[] = {XR_XIR_STRING,i>=3?UINT32_MAX:2,1,i>=3?UINT32_MAX:1};
        for (unsigned n = 0; n < 4; ++n) {
            put32(packet.bytes+found+offsets[n],corrupt[n]); digest_packet(&packet);
            rejected(packet.bytes,packet.length);
            memcpy(packet.bytes+found,pattern,sizeof(pattern)); digest_packet(&packet);
        }
    }
    xr_xir_compile_artifact_free(checked); checked=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    memset(packet.bytes,0xCC,packet.length); xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    for (unsigned i = 0; i < 2; ++i) {
        parameters[i] = XR_XIR_I64;
        CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
        parameters[i] = XR_XIR_STRING;
    }
}
static void string_search_packets(void) {
    XrXirType parameters[] = {XR_XIR_STRING, XR_XIR_STRING, XR_XIR_I64};
    uint32_t operands[] = {0,1,2};
    XrXirInstruction ops[] = {
        {XR_XIR_STRING_INDEX_OF, XR_XIR_I64, {0,3}, {0}, 0, {0}},
        {XR_XIR_STRING_LAST_INDEX_OF, XR_XIR_I64, {0,1}, {0}, 0, {0}},
        {XR_XIR_RETURN, XR_XIR_UNIT, {3,0}, {0}, 0, {0}}};
    XrXirBlock block = {.count=3};
    XrXirFunction function = {"search",6,parameters,3,XR_XIR_I64,&block,1,ops,3,operands,3,.error_type=XR_XIR_NEVER};
    XrXirModule built = {XR_XIR_BUILT,&function,1,NULL,NULL,NULL,NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL, *decoded = NULL;
    CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t pattern[40] = {0};
        put32(pattern,ops[i].op); put32(pattern+4,XR_XIR_I64);
        put32(pattern+8,ops[i].args[0]); put32(pattern+12,ops[i].args[1]);
        size_t found = 0; unsigned matches = 0;
        for (size_t at = 64; at + 40 <= packet.length; ++at)
            if (!memcmp(packet.bytes+at,pattern,40)) { found=at; ++matches; }
        CHECK(matches == 1);
        const unsigned offsets[] = {4,8,12,16,24};
        const uint32_t values[] = {XR_XIR_BOOL,UINT32_MAX,i ? 2u : 2u,1,1};
        for (unsigned j = 0; j < 5; ++j) {
            put32(packet.bytes+found+offsets[j],values[j]); digest_packet(&packet);
            rejected(packet.bytes,packet.length);
            memcpy(packet.bytes+found,pattern,40); digest_packet(&packet);
        }
    }
    xr_xir_compile_artifact_free(checked); checked=NULL;
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK); xr_xir_compile_artifact_free(decoded);decoded=NULL;
    for (unsigned i = 0; i < 3; ++i) {
        XrXirType saved = parameters[i]; parameters[i] = i==2 ? XR_XIR_STRING : XR_XIR_I64;
        CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) == XR_XIR_BAD_TYPE && !checked);
        parameters[i] = saved;
    }
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t saved = operands[i]; operands[i] = i==2 ? 4 : 3;
        CHECK(xir_fixture_check(suite_context, &built, &checked, NULL) != XR_XIR_OK && !checked); operands[i]=saved;
    }
}
#include "xir_enum_checked_fixture.h"
static void enum_packet_cases(void) {
    XrXirArtifact *source = enum_checked_fixture(suite_context), *decoded = NULL, *closed = NULL, *lowered = NULL;
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source, &packet, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(source);source=NULL;
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed, &target, NULL, &lowered, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);decoded=NULL; xr_xir_compile_artifact_free(closed);closed=NULL;
    const XrXirNominalIdentity *identity = xr_xir_compile_artifact_module(lowered)->types->nominals->identities;
    CHECK(identity->kind == XR_XIR_NOMINAL_ENUM && identity->variant_count == 3);
    CHECK(identity->variants[2].field_begin == 1 && !memcmp(identity->variants[2].name.bytes, "Right", 5));
    size_t at = 0;
    for (size_t i = 64; i + 13 <= packet.length; ++i)
        if (!memcmp(packet.bytes + i, "Right", 5)) { at = i + 5; break; }
    CHECK(at); put32(packet.bytes + at, UINT32_MAX); digest_packet(&packet);
    rejected(packet.bytes, packet.length);
    xr_xir_compile_checked_packet_free(&packet); xr_xir_compile_artifact_free(lowered);lowered=NULL;
}

#include "xir_enum_layout_cases.h"
#include "xir_enum_generic_fixture.h"
#include "xir_enum_packet_cases.h"
static void match_fault_shape(void) {
    XrXirInstruction op={XR_XIR_MATCH_FAIL,XR_XIR_UNIT,{0},{0},0, {0}};
    const XrXirBlock block={.count=1};
    const XrXirFunction fn={"fault",5,NULL,0,XR_XIR_UNIT,&block,1,&op,1,NULL,0,.error_type=XR_XIR_NEVER};
    const XrXirModule module={XR_XIR_BUILT,&fn,1,NULL,NULL,NULL,NULL, XR_XIR_PROGRAM, NULL};
    for (unsigned variant=0;variant<7;++variant) {
        op=(XrXirInstruction){XR_XIR_MATCH_FAIL,XR_XIR_UNIT,{0},{0},0, {0}};
        switch (variant) {
        case 1: op.args[0]=1; break;
        case 2: op.args[1]=1; break;
        case 3: op.targets[0]=1; break;
        case 4: op.targets[1]=1; break;
        case 5: op.immediate=442; break;
        case 6: op.type=XR_XIR_I64; break;
        default: break;
        }
        XrXirArtifact *checked=NULL;
        XrXirStatus status=xir_fixture_check(suite_context, &module, &checked, NULL);
        if (variant) { CHECK(status!=XR_XIR_OK && !checked); continue; }
        CHECK(status==XR_XIR_OK && checked);
        XrXirCheckedPacket packet={0}; XrXirArtifact *decoded=NULL;
        CHECK(xr_xir_compile_checked_write(checked, &packet, NULL)==XR_XIR_OK);
        xr_xir_compile_artifact_free(checked);checked=NULL;
        CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL)==XR_XIR_OK);
        CHECK(xr_xir_compile_artifact_module(decoded)->functions[0].instructions[0].op==XR_XIR_MATCH_FAIL);
        xr_xir_compile_checked_packet_free(&packet); xr_xir_compile_artifact_free(decoded);decoded=NULL;
    }
}
#include "xir_release_flow_cases.h"
#include "xir_invoke_checked_cases.h"
#include "xir_nested_instance_cases.h"
#include "xir_task_scope_exit_cases.h"
#include "xir_path_checked_cases.h"
#include "xir_interface_checked_cases.h"
#include "xir_constraint_packet_cases.h"
#include "xir_implementation_packet_cases.h"
#include "xir_generic_method_packet_cases.h"
#include "xir_generic_method_boundary_cases.h"
#include "xir_default_binding_cases.h"
#include "xir_default_owner_tuple_cases.h"
#include "xir_default_invoke_cases.h"
#include "xir_constructor_group_cases.h"
int main(int argc,char **argv) {
    if (argc==2 && !strcmp(argv[1],"--wire-smoke")) {
        consumer_context=consumer_context_default();
        byte_order();generic_method_packet_cases();
        nonescape_bound_prefix();nonescape_cell_capture_contract();nonescape_facts_ownership();nonescape_observer_ownership();
        nonescape_c_callback_contract();nonescape_capture_calls();
        consumer_contexts_free();
        puts("Current Checked field bytes and semantic packet rejection PASS");
        return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--nominal-authority")) {
        consumer_context=consumer_context_default();
        nominal_member_authority();
        consumer_contexts_free();
        puts("Canonical nominal instance authority through Checked and Lowered PASS");
        return 0;
    }
    CHECK(argc==1);
    consumer_context=consumer_context_default();
    constructor_group_cases();
    consumer_context=consumer_context_default();
    default_invoke_cases();
    consumer_context=consumer_context_default();
    default_binding_cases();
    consumer_context=consumer_context_default();
    default_owner_tuple_cases();
    consumer_context=consumer_context_default();
    generic_method_packet_cases();
    consumer_context=consumer_context_default();
    generic_method_boundary_cases();
    consumer_context=consumer_context_default();
    implementation_packet_cases();
    consumer_context=consumer_context_default();
    constraint_packet_cases();
    consumer_context=consumer_context_default();
    interface_checked_cases();
    consumer_context=consumer_context_default();
    path_array_checked_cases(); path_field_checked_cases(); path_ancestor_checked_cases();
    consumer_context=consumer_context_default();
    nested_instance_cases();
    consumer_context=consumer_context_default();
    task_scope_exit_cases();
    consumer_context=consumer_context_default();
    invoke_checked_cases();
    consumer_context=consumer_context_default();
    match_fault_shape(); release_flow_cases();
    consumer_context=consumer_context_default();
    enum_generic_cases(); enum_instruction_packet_cases();
    consumer_context=consumer_context_default();
    enum_storage_layout(); enum_tag_widths();
    consumer_context=consumer_context_default();
    enum_packet_cases();
    consumer_context=consumer_context_default();
    string_search_packets();
    consumer_context=consumer_context_default();
    string_query_contracts();
    consumer_context=consumer_context_default();
    nominal_callable_components();
    consumer_context=consumer_context_default();
    uninitialized_packet();
    for (unsigned invalid = 1; invalid <= 11; ++invalid) CHECK(!struct_set_checked(suite_context, invalid));
    for (unsigned invalid = 1; invalid <= 11; ++invalid) CHECK(!struct_ops_checked(suite_context, invalid));
    consumer_context=consumer_context_default();
    nominal_member_authority();
    consumer_context=consumer_context_default();
    nominal_storage_layout();
    consumer_context=consumer_context_default();
    nominal_field_graph();
    consumer_context=consumer_context_default();
    nominal_projection_cases();
    consumer_context=consumer_context_default();
    deep_nominal_fields();
    consumer_context=consumer_context_default();
    nominal_packet_cases();
    consumer_context=consumer_context_default();
    array_checked_cases();
    consumer_context=consumer_context_default();
    constructed_contracts();
    consumer_context=consumer_context_default();
    cell_checked_cases();
    consumer_context=consumer_context_default();
    capture_rejections(); capture_packet_rejection();
    nonescape_bound_prefix();
    nonescape_cell_capture_contract();
    nonescape_facts_ownership();
    nonescape_observer_ownership();
    nonescape_c_callback_contract();
    nonescape_capture_calls();
    consumer_context=consumer_context_default();
    generic_callable_contracts(); generic_callable_depth();
    consumer_context=consumer_context_default();
    callable_contracts(); function_ir_rejections();
    XrXirArtifact *checked = checked_fixture(suite_context), *decoded = NULL;
    CHECK(xr_xir_checked_effects_read(NULL, 0).status == XR_XIR_BAD_STRUCTURE);
    const uint32_t last = checked->module.function_count - 1;
    CHECK(xr_xir_checked_effects_read(checked, last + 1).status == XR_XIR_BAD_VALUE);
    CHECK(xr_xir_checked_effects_read(checked, UINT32_MAX).status == XR_XIR_BAD_VALUE);
    CHECK(xr_xir_checked_effects_read(checked, last).status == XR_XIR_OK);
    const XrXirEffectFacts original = xr_xir_checked_effects_read(checked, 3);
    CHECK(original.status == XR_XIR_OK);
    {
        XrXirArtifact unavailable = *checked;
        unavailable.checked_effects = NULL;
        CHECK(xr_xir_checked_effects_read(&unavailable, last).status == XR_XIR_BAD_STRUCTURE);
        unavailable = *checked;
        ++unavailable.module.function_count;
        CHECK(xr_xir_checked_effects_read(&unavailable, last).status == XR_XIR_BAD_STRUCTURE);
        unavailable = *checked;
        unavailable.evaluation_only = 1;
        CHECK(xr_xir_checked_effects_read(&unavailable, last).status == XR_XIR_BAD_STAGE);
    }
    XrXirCheckedPacket packet = {0}, second = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(checked, &second, NULL) == XR_XIR_OK);
    CHECK(packet.length == second.length && !memcmp(packet.bytes, second.bytes, packet.length));
    xr_xir_compile_checked_packet_free(&second);
    checked->module.stage = XR_XIR_BUILT;
    CHECK(xr_xir_checked_effects_read(checked, last).status == XR_XIR_BAD_STAGE);
    CHECK(xr_xir_compile_checked_write(checked, &second, NULL) == XR_XIR_BAD_STAGE && !second.bytes);
    checked->module.stage = XR_XIR_LOWERED;
    CHECK(xr_xir_checked_effects_read(checked, last).status == XR_XIR_BAD_STAGE);
    CHECK(xr_xir_compile_checked_write(checked, &second, NULL) == XR_XIR_BAD_STAGE && !second.bytes);
    checked->module.stage = XR_XIR_CHECKED;
    checked->target.architecture = XR_XIR_HOST_ARCHITECTURE;
    CHECK(xr_xir_compile_checked_write(checked, &second, NULL) == XR_XIR_BAD_LAYOUT && !second.bytes);
    checked->target.architecture = 0;
    boundaries(&packet); semantic_attacks(&packet); declaration_attacks(&packet); byte_order();
    CHECK(xr_xir_compile_checked_read(suite_context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(decoded, &second, NULL) == XR_XIR_OK);
    CHECK(packet.length == second.length && !memcmp(packet.bytes, second.bytes, packet.length));
    xr_xir_compile_artifact_free(checked);checked=NULL;
    memset(packet.bytes, 0xCC, packet.length); xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_checked_packet_free(&second);
    CHECK(xr_xir_compile_artifact_verify(decoded, NULL) == XR_XIR_OK);
    /* main writes the root module's mutable string. The copied facts outlive its producer. */
    CHECK(original.root.requires_root && !original.root.unresolved && !original.root.requires_pinned &&
        original.control.suspend == XR_XIR_EFFECT_NONE && original.control.throws == XR_XIR_EFFECT_NONE);
    const XrXirDeclarations *d = xr_xir_compile_artifact_module(decoded)->declarations;
    CHECK(d->literal_count == 5 && d->literals[0].length == 5 && d->literals[0].bytes[1] == 0);
    CHECK(d->literals[4].length == 0 && !d->literals[4].bytes);
    xr_xir_compile_artifact_free(decoded);decoded=NULL;
    puts("Checked packet canonical bytes, hostile input and independent ownership passed");
    consumer_contexts_free();
    return 0;
}
