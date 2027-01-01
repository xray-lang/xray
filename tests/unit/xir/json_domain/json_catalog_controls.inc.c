/* Independent receiving/import failure atomicity for the folded JSON domain.
 * Included by test_json_domain.c after the controlled check_script helper.
 */
#include "xir/xxir_operand_roles.h"
#include "xir/xxir_internal.h"

static void json_catalog_failures(const XrXirLibraryInput *input) {
    const size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    size_t sites=0;
    for(size_t p=0;p<=sites;p=fault_point_next(p,sites+1)) {
        source_fixture_compile_attempts=0;source_fixture_compile_fail_at=p?p-1:SIZE_MAX;
        source_fixture_compile_injected=false;
        XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
        XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
        XrXirLibraryCatalog *catalog=NULL;
        XrXirStatus status=xir_compile_resource_status(xr_compile_resources_new(&limits,&context.resources));
        if(status==XR_XIR_OK)status=xr_xir_compile_library_catalog_new_v2(&context,input,1,&catalog);
        if(!p) {
            if(status!=XR_XIR_OK)fprintf(stderr,"JSON measured Catalog status=%u\n",(unsigned)status);
            CHECK(status==XR_XIR_OK && catalog);sites=source_fixture_compile_attempts;CHECK(sites);
        }
        else {CHECK(status==XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected && !catalog);}
        xr_xir_compile_library_catalog_free(catalog);
        if(context.resources)xr_compile_resources_release(context.resources);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    printf("Folded JSON Catalog FI: receiving=%zu\n",sites);
}
static void json_consumer_failures(const XrXirLibraryCatalog *catalog,const char *text) {
    const size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    const XrXirCompileContext *context=xr_xir_compile_library_catalog_context(catalog);
    CHECK(context && context->resources);
    size_t sites=0;
    for(size_t p=0;p<=sites;p=fault_point_next(p,sites+1)) {
        source_fixture_compile_attempts=0;source_fixture_compile_fail_at=p?p-1:SIZE_MAX;
        source_fixture_compile_injected=false;
        XrXirSourceResult result={0};
        XrXirStatus status=check_script(context,"consumer.xr",text,XR_XIR_PROGRAM,catalog,NULL,&result);
        if(!p) {CHECK(status==XR_XIR_OK && result.checked);sites=source_fixture_compile_attempts;CHECK(sites);}
        else {CHECK(status==XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected && !result.checked && !result.snapshot);}
        xr_xir_compile_source_result_free(&result);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    size_t polls=0;
    for(size_t p=0;p<=polls;p=fault_point_next(p,polls+1)) {
        JsonColdCancel state={0,p?p:SIZE_MAX};XrCompileRequestControl control={0};
        XrCompileRequestOptions options={.cancel_poll=json_cold_cancel,.cancel_context=&state};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        XrXirSourceResult result={0};
        XrXirStatus status=check_script(context,"consumer.xr",text,XR_XIR_PROGRAM,catalog,&control,&result);
        if(!p) {CHECK(status==XR_XIR_OK && result.checked);polls=state.polls;CHECK(polls);}
        else {CHECK(status==XR_XIR_CANCELLED && !result.checked && !result.snapshot);}
        xr_xir_compile_source_result_free(&result);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    printf("Folded JSON consumer import: FI=%zu cancellation-prefixes=%zu\n",sites,polls);
}

static void json_capability_catalog_refusal(const XrXirCompileContext *work,
    const XrXirLibraryCatalog *catalog, const char *text) {
    XrXirSourceResult result = {0};
    CHECK(check_script(work, "consumer.xr", text, XR_XIR_PROGRAM, catalog, NULL, &result) == XR_XIR_BAD_TYPE);
    CHECK(!result.checked && !result.snapshot);
    xr_xir_compile_source_result_free(&result);
}

static void json_record_map_catalog_receipt(const XrXirCompileContext *context, const XrXirArtifact *artifact,
    XrXirStatus expected) {
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(artifact, &packet, NULL) == XR_XIR_OK);
    XrXirLibraryModuleInput binding = {{XR_MODULE_IDENTITY_SCRIPT, NULL, JSON_LIBRARY_ROOT}, "record-map.xr"};
    XrXirLibraryInput input = {.packet=packet.bytes,.length=packet.length,.modules=&binding,.module_count=1};
    xr_sha256(packet.bytes, packet.length, input.sha256);
    XrXirLibraryCatalog *catalog = NULL;
    const size_t live = source_fixture_compile_live, bytes = source_fixture_compile_bytes;
    CHECK(xr_xir_compile_library_catalog_new_v2(context, &input, 1, &catalog) == expected);
    CHECK((catalog != NULL) == (expected == XR_XIR_OK));
    xr_xir_compile_library_catalog_free(catalog);
    CHECK(source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
    xr_xir_compile_checked_packet_free(&packet);
}

static void json_record_map_catalog(void) {
    static const char provider[] =
        "struct Row { name: string; value: i64 }\n"
        "struct Peer { name: string; value: i64 }\n"
        "export fn transaction() -> i64 {\n"
        "    const key = \"steel\"\n"
        "    const row = Row{name: key, value: 7}\n"
        "    const peer = Peer{name: key, value: 11}\n"
        "    var records = Map<string, Row>()\n"
        "    records.set(key, row)\n"
        "    return peer.value\n"
        "}\n";
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceResult source = {0};
    CHECK(check_script(&context, "record-map.xr", provider, XR_XIR_LIBRARY, NULL, NULL, &source) == XR_XIR_OK);
    json_record_map_catalog_receipt(&context, source.checked, XR_XIR_OK);

    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    XrXirStatus status = XR_XIR_OK;
    XrXirFunction *functions = xir_compile_copy(&context, module->functions,
        module->function_count * sizeof(*functions), &status);
    CHECK(functions && status == XR_XIR_OK);
    XrXirFunction *body = NULL;
    uint32_t empty = UINT32_MAX, set = UINT32_MAX;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        for (uint32_t i = 0; i < functions[f].instruction_count; ++i) {
            const XrXirInstruction *op = &functions[f].instructions[i];
            if (op->op == XR_XIR_MAP_NEW) { CHECK(!body); body = &functions[f]; empty = i; }
            if (op->op == XR_XIR_MAP_SET) { CHECK(body == &functions[f]); set = i; }
        }
    }
    CHECK(body && empty < set);
    XrXirInstruction *instructions = xir_compile_copy(&context, body->instructions,
        body->instruction_count * sizeof(*instructions), &status);
    CHECK(instructions && status == XR_XIR_OK);
    uint32_t *operands = xir_compile_alloc(&context, (body->operand_count + 2) * sizeof(*operands), &status);
    CHECK(operands && status == XR_XIR_OK);
    memcpy(operands, body->operands, body->operand_count * sizeof(*operands));
    body->instructions = instructions;
    body->operands = operands;
    XrXirType row = xr_xir_map_element(module->types, instructions[empty].type);
    uint32_t peer = UINT32_MAX, insertion = 0;
    for (uint32_t i = 0; i < empty; ++i) {
        if (instructions[i].op == XR_XIR_STRUCT_NEW && instructions[i].type != row)
            peer = body->parameter_count + i;
        if (xr_xir_op_uses_operand_table(instructions[i].op)) insertion += instructions[i].args[1];
    }
    const uint32_t values = instructions[set].args[0];
    CHECK(instructions[empty].args[1] == 0 && instructions[set].args[1] == 3 && peer < body->parameter_count + empty);
    CHECK(operands[values+1] < body->parameter_count + empty && operands[values+2] < body->parameter_count + empty);

    XrXirModule built = *module;
    built.stage = XR_XIR_BUILT;
    built.provenance = NULL;
    built.functions = functions;
    XrXirArtifact *checked = NULL;
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(source.checked);
    uint32_t key = operands[values+1], member = operands[values+2];
    operands[values+2] = peer;
    CHECK(xir_check(&context, &built, construction, &checked, NULL, NULL) == XR_XIR_BAD_TYPE && !checked);
    operands[values+2] = member;

    /* A constructor that starts with an entry is as good as an empty one. */
    memmove(operands + insertion + 2, operands + insertion,
        (body->operand_count - insertion) * sizeof(*operands));
    operands[insertion] = key;
    operands[insertion+1] = member;
    body->operand_count += 2;
    instructions[empty].args[0] = insertion;
    instructions[empty].args[1] = 2;
    for (uint32_t i = empty + 1; i < body->instruction_count; ++i)
        if (xr_xir_op_uses_operand_table(instructions[i].op) && instructions[i].args[1])
            instructions[i].args[0] += 2;
    XrXirDiagnostic diagnostic = {0};
    status = xir_check(&context, &built, construction, &checked, &diagnostic, NULL);
    if (status != XR_XIR_OK)
        fprintf(stderr, "Record Map checked constructor: %u (function %u block %u instruction %u)\n",
            (unsigned)status, diagnostic.function, diagnostic.block, diagnostic.instruction);
    CHECK(status == XR_XIR_OK && checked);
    json_record_map_catalog_receipt(&context, checked, XR_XIR_OK);
    xr_xir_compile_artifact_free(checked);

    xr_compile_resources_free(operands);
    xr_compile_resources_free(instructions);
    xr_compile_resources_free(functions);
    xr_xir_compile_source_result_free(&source);
    xr_compile_resources_release(context.resources);
    zero();
    puts("Checked record Map: empty, nonempty and local set admitted, wrong row rejected");
}

static void json_bound_packet(const char *bound, XrXirCheckedPacket *packet) {
    char program[512];
    int length = snprintf(program, sizeof(program),
        "fn encode<T>() -> i64 where T: JSON.Encodable {return 1}\n"
        "fn forward<U>() -> i64 where U: %s {return encode<U>()}\n"
        "var result=forward<i64>()\n", bound);
    CHECK(length > 0 && (size_t)length < sizeof(program));
    XrXirSourceResult checked = {0};
    CHECK(check_text(program, (size_t)length, NULL, &checked) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(checked.checked, packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&checked);
}

static void json_refresh_packet_digest(XrXirCheckedPacket *packet) {
    XrSHA256Context digest;
    CHECK(packet->length >= 64);
    xr_sha256_init(&digest);
    xr_sha256_update(&digest, packet->bytes, 32);
    xr_sha256_update(&digest, packet->bytes + 64, packet->length - 64);
    xr_sha256_final(&digest, packet->bytes + 32);
}

static void json_cold_bound_entailment(void) {
    XrXirCheckedPacket original = {0}, stronger = {0};
    json_bound_packet("JSON.Encodable", &original);
    json_bound_packet("JSON.Encodable & JSON.Decodable", &stronger);
    CHECK(original.length == stronger.length && original.length > 64);
    /* Both producers checked their forwarding call. Only the declared second
     * marker changes in the payload, which locates the actual caller's word. */
    size_t offset = 0;
    for (size_t i = 64; i < original.length; ++i) {
        if (original.bytes[i] == stronger.bytes[i]) continue;
        CHECK(!offset && i > 64 && original.bytes[i] == 0 && stronger.bytes[i] == 1);
        offset = i;
    }
    CHECK(offset && stronger.bytes[offset - 1] == XR_XIR_CONSTRAINT_JSON_ENCODABLE);

    XrXirCompileContext receiving = {.limits = xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    CHECK(xr_compile_resources_new(&limits, &receiving.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *reopened = NULL;
    CHECK(xr_xir_compile_checked_read(&receiving, stronger.bytes, stronger.length, &reopened, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(reopened);
    reopened = NULL;
    /* Removing the encoding bound from this real caller leaves its call to
     * encode<U> unsupported despite a complete packet and a valid digest. */
    stronger.bytes[offset - 1] = 0;
    json_refresh_packet_digest(&stronger);
    CHECK(xr_xir_compile_checked_read(&receiving, stronger.bytes, stronger.length, &reopened, NULL) == XR_XIR_BAD_TYPE);
    CHECK(!reopened);
    xr_compile_resources_release(receiving.resources);
    xr_xir_compile_checked_packet_free(&stronger);
    xr_xir_compile_checked_packet_free(&original);
    zero();
}

static void json_reject_contract_132(void) {
    /* A complete Windows x64 packet for "var message:JSON.Value=null".
     * Its original reader accepted the packet after the producer retired. */
    static const uint8_t previous[803] = {
        [0] = 0x58, 0x52, 0x43, 0x48, 0x4b, [8] = 0x2c, [12] = 0x84, [16] = 0x02, [20] = 0x01,
        0x01, 0x1f, [24] = 0xe3, 0x02, [32] = 0xc2, 0x63, 0x20, 0x26, 0xcd, 0xfa, 0xa9, 0x33,
        0x0e, 0xd3, 0xd2, 0x8a, 0x50, 0xc6, 0x3b, 0x70, 0x02, 0x17, 0xb0, 0x20, 0x1f, 0x0b, 0xda,
        0x11, 0xe4, 0x27, 0xc0, 0xea, 0xa4, 0xd0, 0x6d, 0x3f, [68] = 0x02, [72] = 0x01,
        [76] = 0x05, [80] = 0x24, 0x69, 0x6e, 0x69, 0x74, [101] = 0x0e, [105] = 0x01,
        [113] = 0x04, [125] = 0x04, [129] = 0xe8, [133] = 0x13, [169] = 0x3b, [174] = 0x01,
        [209] = 0x05, [217] = 0x01, [249] = 0x21, [293] = 0x06, [297] = 0x24, 0x65, 0x6e, 0x74,
        0x72, 0x79, [315] = 0x02, [319] = 0x11, [323] = 0x01, [331] = 0x02, [343] = 0x02,
        [347] = 0x02, [351] = 0x02, [387] = 0x21, [431] = 0x01, [435] = 0x01, [447] = 0x01,
        [451] = 0x29, [455] = 0x6d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 0x2d, 0x6d, 0x6f, 0x64, 0x75,
        0x6c, 0x65, 0x2d, 0x76, 0x31, 0x3a, 0x69, 0x64, 0x3d, 0x31, 0x38, 0x3a, 0x66, 0x6f, 0x6c,
        0x64, 0x65, 0x64, 0x2d, 0x6a, 0x73, 0x6f, 0x6e, 0x2d, 0x64, 0x6f, 0x6d, 0x61, 0x69, 0x6e,
        [613] = 0x01, [616] = 0x01, [640] = 0x01, [652] = 0x03, [660] = 0x13, [680] = 0x01,
        [688] = 0x07, [692] = 0x6d, 0x65, 0x73, 0x73, 0x61, 0x67, 0x65, [727] = 0x01,
        [731] = 0x02, [739] = 0x04, [775] = 0x02,
    };
    static const uint8_t original_sha256[32] = {
        0xd9, 0xc5, 0x0d, 0x6d, 0x51, 0x63, 0xc1, 0x99,
        0x49, 0xaa, 0x81, 0xcf, 0x9f, 0x12, 0x03, 0x7a,
        0xb4, 0x12, 0x97, 0x16, 0x7d, 0x51, 0xcb, 0x5e,
        0x3e, 0x6d, 0xd2, 0xf4, 0x7a, 0xf4, 0x56, 0x85,
    };
    uint8_t digest[32];
    xr_sha256(previous, sizeof(previous), digest);
    CHECK(memcmp(digest, original_sha256, sizeof(digest)) == 0);
    XrXirCompileContext receiving = {.limits = xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    CHECK(xr_compile_resources_new(&limits, &receiving.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *artifact = NULL;
    CHECK(xr_xir_compile_checked_read(&receiving, previous, sizeof(previous), &artifact, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(!artifact);
    xr_compile_resources_release(receiving.resources);
    zero();
}

static void json_recursive_budget_case(const char *program, uint32_t kind, const char *nominal) {
    XrXirSourceResult producer = {0};
    CHECK(check_text(program, strlen(program), NULL, &producer) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(producer.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&producer);
    XrXirCompileContext work = {.limits = xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    CHECK(xr_compile_resources_new(&limits, &work.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *owned = NULL;
    CHECK(xr_xir_compile_checked_read(&work, packet.bytes, packet.length, &owned, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    const XrXirModule *module = xr_xir_compile_artifact_module(owned);
    XrXirType subject = XR_XIR_UNIT;
    for (uint32_t index = 0; index < module->types->count; ++index) {
        XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + index);
        XrXirTypeDescription info;
        CHECK(xr_xir_compile_type_description(&work, module->types, type, &info) == XR_XIR_OK);
        if (info.kind == kind && (!nominal ||
            (info.name.length == strlen(nominal) && !memcmp(info.name.bytes, nominal, info.name.length))))
            subject = type;
    }
    CHECK(subject != XR_XIR_UNIT);
    const XrXirProofContext proof = {module, {XR_XIR_CONTEXT_CLOSED, 0, 0}};
    size_t active = source_fixture_compile_live, bytes = source_fixture_compile_bytes;
    const uint32_t marker = XR_XIR_CONSTRAINT_JSON_ENCODABLE;
    size_t allocations = 0;
    for (size_t p = 0; p <= allocations; p = fault_point_next(p, allocations + 1)) {
        source_fixture_compile_attempts = 0;
        source_fixture_compile_fail_at = p ? p - 1 : SIZE_MAX;
        source_fixture_compile_injected = false;
        XrXirStatus status = xr_xir_compile_type_markers_prove(&work, &proof, subject, marker);
        if (!p) {
            CHECK(status == XR_XIR_OK);
            allocations = source_fixture_compile_attempts;
            CHECK(allocations);
        } else CHECK(status == XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected);
        CHECK(source_fixture_compile_live == active && source_fixture_compile_bytes == bytes);
    }
    source_fixture_compile_fail_at = SIZE_MAX;
    uint32_t low = 0, high = work.limits.instructions;
    while (high - low > 1) {
        work.limits.instructions = low + (high - low) / 2;
        XrXirStatus status = xr_xir_compile_type_markers_prove(&work, &proof, subject, marker);
        CHECK(status == XR_XIR_OK || status == XR_XIR_BUDGET);
        if (status == XR_XIR_OK) high = work.limits.instructions;
        else low = work.limits.instructions;
    }
    work.limits.instructions = high - 1;
    CHECK(xr_xir_compile_type_markers_prove(&work, &proof, subject, 0) == XR_XIR_OK);
    CHECK(xr_xir_compile_type_markers_prove(&work, &proof, subject, marker) == XR_XIR_BUDGET);
    work.limits.instructions = high;
    size_t polls = 0;
    for (size_t p = 0; p <= polls; p = fault_point_next(p, polls + 1)) {
        JsonColdCancel state = {0, p ? p : SIZE_MAX};
        XrCompileRequestOptions options = {.cancel_poll=json_cold_cancel, .cancel_context=&state};
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XrXirStatus status = xir_compile_type_markers_prove_controlled(&work, &proof, subject, marker, &control);
        if (!p) {
            CHECK(status == XR_XIR_OK && state.polls);
            polls = state.polls;
        } else CHECK(status == XR_XIR_CANCELLED);
        CHECK(source_fixture_compile_live == active && source_fixture_compile_bytes == bytes);
    }
    printf("JSON proof for %s: work=%u allocations=%zu cancellation-prefixes=%zu\n",
        nominal ? nominal : "nested data union", high, allocations, polls);
    xr_xir_compile_artifact_free(owned);
    xr_compile_resources_release(work.resources);
    zero();
}

static void json_recursive_budget(void) {
    json_recursive_budget_case("struct Node {children:Array<Node>}\n"
        "fn encode<T>() -> i64 where T: JSON.Encodable {return 1}\nvar n=encode<Node>()\n",
        XR_XIR_TYPE_NOMINAL, "Node");
    json_recursive_budget_case("type Wire = Array<(i64, string)> | string\n"
        "fn encode<T>() -> i64 where T: JSON.Encodable {return 1}\nvar n=encode<Wire>()\n",
        XR_XIR_TYPE_DATA_UNION, NULL);
}
