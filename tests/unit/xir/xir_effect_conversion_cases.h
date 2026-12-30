/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_effect_conversion_cases.h - Conversion deltas retain one equation owner
 */
#ifndef XIR_EFFECT_CONVERSION_CASES_H
#define XIR_EFFECT_CONVERSION_CASES_H

typedef struct ConversionPreparation {
    EffectLifetimePreparation lifetime;
    XrXirInstruction *copy;
    const XrXirModule *module;
    bool refined;
} ConversionPreparation;

static XrXirStatus conversion_observe(void *context,const XrXirModule *module,
    uint32_t function,uint32_t instruction,const XrXirInstruction *op) {
    ConversionPreparation *preparation = context;
    return effect_lifetime_observe(&preparation->lifetime,module,function,instruction,op);
}
static XrXirStatus conversion_points(void *context,const XirExecutionOwner *execution,
    XirStorageFlow *storage,bool final,bool *ready) {
    ConversionPreparation *preparation = context;
    return effect_lifetime_points(&preparation->lifetime,execution,storage,final,ready);
}
static XrXirStatus conversion_prepare(void *context,const XirExecutionOwner *execution,
    XirStorageFlow *storage,const XirRestrictionReceiver *receiver) {
    ConversionPreparation *preparation = context;
    return effect_lifetime_finish(&preparation->lifetime,execution,storage,receiver);
}
/* Keep the target pure while varying only the fact at its reference. */
static void conversion_reference_read(const XrXirEffects *effects) {
    XirEffectReference read = xir_effects_construction_reference(&effect_context, effects, effects->count, 1, 0, 0);
    CHECK(read.status == XR_XIR_OK && read.target == 0 && !read.mask);
    const EffectCheckedRoots *roots = effects->checked_roots;
    EffectCheckFunction *row = &roots->function[1];
    EffectCheckNode *site = &roots->node[row->first + row->parameters];
    EffectCheckNode saved = *site;
    site->closed = EFFECT_ROOT_REQUIRED | EFFECT_ROOT_PINNED;
    read = xir_effects_construction_reference(&effect_context, effects, effects->count, 1, 0, 0);
    CHECK(read.status == XR_XIR_OK && read.target == 0 &&
        read.mask == (XR_XIR_CALLABLE_ROOT_REQUIRED | XR_XIR_CALLABLE_ROOT_PINNED));
    site->deferred = true;
    read = xir_effects_construction_reference(&effect_context, effects, effects->count, 1, 0, 0);
    CHECK(read.status == XR_XIR_OK && read.target == 0 && read.mask == XR_XIR_CALLABLE_ROOT_UNRESOLVED);
    site->function = 0;
    read = xir_effects_construction_reference(&effect_context, effects, effects->count, 1, 0, 0);
    CHECK(read.status == XR_XIR_BAD_STRUCTURE && read.target == 0 && !read.mask);
    *site = saved;
    uint32_t parameters = row->parameters;
    row->parameters = row->values + 1;
    read = xir_effects_construction_reference(&effect_context, effects, effects->count, 1, 0, 0);
    CHECK(read.status == XR_XIR_BAD_STRUCTURE && read.target == 0 && !read.mask);
    row->parameters = parameters;
}
static bool conversion_call_waits(const ConversionPreparation *preparation, const XrXirEffects *effects) {
    uint8_t facts[4] = {0};
    XirEffectInput input = {.module = preparation->module};
    CHECK(input.module->functions[1].instruction_count == sizeof(facts));
    CHECK(xir_effects_instructions_read(&effect_context, input, effects, 1, facts) == XR_XIR_OK);
    return (facts[2] & XIR_INSTRUCTION_SUSPENDS) != 0;
}
static void conversion_access(const ConversionPreparation *preparation, const XrXirEffects *effects, XrXirStatus expected) {
    bool valid = true;
    for (uint32_t f = 1; f < preparation->module->function_count; ++f) {
        bool loans = false;
        CHECK(effect_checked_access_read(&effect_context, effects, preparation->module, f, &loans) == expected && !loans);
        XrXirStatus status = effect_checked_access_read(&effect_context, effects, preparation->module, f, NULL);
        if (status != expected) {
            const EffectCheckedRoots *roots = effects->checked_roots;
            fprintf(stderr, "conversion access opcode%u function%u denied%u status%u expected%u\n",
                preparation->copy->op, f, roots->node[roots->function[f].root].access_denied, status, expected);
            valid = false;
        }
    }
    CHECK(valid);
}
/* A known reference and its copy follow their source. Changing just the
 * upper bound of their type must not schedule the entire graph again. */
static void conversion_known_source(const ConversionPreparation *preparation, const XrXirEffects *effects) {
    const XrXirModule *module = preparation->module;
    const EffectCheckedRoots *roots = effects->checked_roots;
    uint32_t first = roots->function[1].first;
    XrXirTypeNode pure = module->types->nodes[0];
    pure.flags = 0;
    XrXirTypes narrowed = {.nodes = &pure, .count = 1};
    const XrXirTypes *types[] = {&narrowed, module->types};
    for (uint32_t i = 0; i < 2; ++i) {
        size_t allocations = attempts;
        CHECK(xir_effects_construction_types(&effect_context, effects, 1, types[i], &module->functions[1]) == XR_XIR_OK);
        CHECK(roots->node[first].type_mask == (i ? EFFECT_ROOT_UNRESOLVED : 0));
        CHECK(roots->node[first + 1].type_mask == roots->node[first].type_mask);
        CHECK(!roots->refinement_dirty);
        CHECK(xir_effects_construction_close(&effect_context, effects, NULL) == XR_XIR_OK && attempts == allocations);
        conversion_reference_read(effects);
        conversion_access(preparation, effects, XR_XIR_OK);
        CHECK(!conversion_call_waits(preparation, effects));
    }
}
static XrXirStatus conversion_refine(void *context,const XrXirEffects *effects,bool *changed) {
    ConversionPreparation *preparation = context;
    XrXirInstruction *copy = preparation->copy;
    *changed = !preparation->refined;
    if (!*changed) return XR_XIR_OK;
    conversion_reference_read(effects);
    const EffectCheckedRoots *roots = effects->checked_roots;
    XrXirRootEffects before = {0};
    XrXirStatus status = effect_checked_function_root(roots, 1, &before);
    if (status != XR_XIR_OK) return status;
    CHECK(!before.requires_root && !before.unresolved);
    conversion_access(preparation, effects, XR_XIR_OK);
    CHECK(!conversion_call_waits(preparation, effects));
    uint32_t caller = roots->function[1].root;
    CHECK(roots->pending_count == 1 && roots->pending[0].kind == EFFECT_CHECK_HIGHER_ORDER);
    uint32_t receiver = roots->pending[0].receiver_alias;
    CHECK(receiver < roots->aliases && roots->alias[receiver].source == roots->pending[0].receiver);
    CHECK(!roots->alias[receiver].root && !roots->alias[receiver].callable_origin);
    CHECK(!roots->alias[receiver].module_transfer);
    uint32_t dependencies = roots->dependencies;
    CHECK(!(effect_check_suspend_bits(roots,caller)[0] & 1u));
    conversion_known_source(preparation, effects);
    copy->op = XR_XIR_FUNCTION_WEAKEN;
    XirEffectConversion conversion = {XR_XIR_FUNCTION_WEAKEN,XR_XIR_CALLABLE_ROOT_UNRESOLVED,true};
    status = xir_effects_construction_conversion(&effect_context,effects,1,1,&conversion);
    if (status == XR_XIR_OK) status = xir_effects_construction_close(&effect_context,effects,NULL);
    XrXirRootEffects after = {0};
    if (status == XR_XIR_OK) status = effect_checked_function_root(roots, 1, &after);
    if (status == XR_XIR_OK) {
        CHECK(!after.requires_root && after.unresolved);
        conversion_access(preparation, effects, XR_XIR_UNRESOLVED);
        CHECK(conversion_call_waits(preparation, effects));
        CHECK(roots->dependencies == dependencies && roots->pending[0].receiver_alias == receiver);
        CHECK(roots->alias[receiver].root && roots->alias[receiver].callable_origin);
        CHECK(roots->alias[receiver].module_transfer == EFFECT_MODULE_TRANSFER_EXECUTE);
        CHECK(effect_check_suspend_bits(roots,caller)[0] & 1u);
    }
    if (status == XR_XIR_OK) {
        size_t allocations = attempts;
        status = xir_effects_construction_conversion(&effect_context,effects,1,1,&conversion);
        if (status == XR_XIR_OK) status = xir_effects_construction_close(&effect_context,effects,NULL);
        CHECK(attempts == allocations);
    }
    if (status == XR_XIR_OK) {
        copy->op = XR_XIR_COPY;
        conversion = (XirEffectConversion){.operation=XR_XIR_COPY};
        status = xir_effects_construction_conversion(&effect_context,effects,1,1,&conversion);
        if (status == XR_XIR_OK) status = xir_effects_construction_close(&effect_context,effects,NULL);
        XrXirRootEffects restored = {0};
        if (status == XR_XIR_OK) status = effect_checked_function_root(roots, 1, &restored);
        if (status == XR_XIR_OK) {
            CHECK(!restored.requires_root && !restored.unresolved);
            conversion_access(preparation, effects, XR_XIR_OK);
            CHECK(!roots->root_witnesses[caller][XR_XIR_ROOT_CHAIN_UNRESOLVED].cause);
            CHECK(!conversion_call_waits(preparation, effects));
            CHECK(roots->dependencies == dependencies && roots->pending[0].receiver_alias == receiver);
            CHECK(!roots->alias[receiver].root && !roots->alias[receiver].callable_origin);
            CHECK(!roots->alias[receiver].module_transfer);
            CHECK(!(effect_check_suspend_bits(roots,caller)[0] & 1u));
            size_t allocations = attempts;
            status = xir_effects_construction_conversion(&effect_context,effects,1,1,&conversion);
            if (status == XR_XIR_OK) status = xir_effects_construction_close(&effect_context,effects,NULL);
            CHECK(attempts == allocations);
        }
    }
    if (status == XR_XIR_OK) preparation->refined = true;
    return status;
}

static XrXirStatus conversion_owner_case(bool nested) {
    XrXirTypeNode callable = {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,
        .result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes=&callable,.count=1};
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirInstruction leaf[] = {{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
        {.op=XR_XIR_RETURN,.args={0}}};
    XrXirInstruction caller[] = {{.op=XR_XIR_FUNCTION_REF,.type=fn},
        {.op=XR_XIR_COPY,.type=fn,.args={0}},
        {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_RETURN,.args={2}}};
    XrXirInstruction outer[] = {{.op=XR_XIR_CALL,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_RETURN,.args={0}}};
    XrXirBlock blocks[] = {{.count=2},{.count=4},{.count=2}};
    XrXirFunction functions[] = {
        {.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,.instructions=leaf,.instruction_count=2,.blocks=blocks,.block_count=1},
        {.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,.instructions=caller,.instruction_count=4,.blocks=blocks+1,.block_count=1},
        {.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,.instructions=outer,.instruction_count=2,.blocks=blocks+2,.block_count=1}};
    XrXirModule module = {.stage=XR_XIR_BUILT,.types=&types,.functions=functions,.function_count=nested ? 3u : 2u};
    XrXirDiagnostic diagnostic = {0};
    ConversionPreparation preparation = {.lifetime={.failure=
        {XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0}},.copy=&caller[1],.module=&module};
    XrXirRootRefiner refiner = {.context=&preparation,.update=conversion_refine,.observe=conversion_observe,
        .points=conversion_points,.prepare=conversion_prepare};
    XrXirConstruction *construction = NULL;
    XrXirEffects *pending = NULL,*effects = NULL;
    XrXirStatus status = xir_fixture_module_construction(&effect_context,&module,&construction);
    if (status == XR_XIR_OK) status = xr_xir_escape_builder_new(&effect_context,&module,NULL,NULL,&preparation.lifetime.builder);
    if (status == XR_XIR_OK) status = xir_effects_prepare_verified_input(&effect_context,
        (XirEffectInput){&module,construction,NULL},&refiner,&pending,&diagnostic);
    if (status != XR_XIR_OK && !injected) fprintf(stderr,"conversion prepare status%u\n",status);
    if (status == XR_XIR_OK) status = xir_effects_finish_prepared_input(&effect_context,
        (XirEffectInput){&module,construction,NULL},&refiner,&pending,&effects,&diagnostic);
    if (status != XR_XIR_OK && !injected) fprintf(stderr,"conversion finish status%u f%u i%u\n",status,diagnostic.function,diagnostic.instruction);
    CHECK(!pending);
    if (status == XR_XIR_OK) {
        XrXirEffectFacts final = xr_xir_effects_read(effects, 1);
        CHECK(final.status == XR_XIR_OK && !final.root.unresolved);
        const EffectCheckedRoots *roots = effects->checked_roots;
        CHECK(!roots->root_witnesses[roots->function[1].root][XR_XIR_ROOT_CHAIN_UNRESOLVED].cause);
    }
    xr_xir_compile_effects_free(effects);
    xr_xir_escape_builder_free(preparation.lifetime.builder);
    xr_xir_compile_construction_free(construction);
    return status;
}

static void conversion_module_slots(void) {
    const char *fixtures[] = {"module_double.xr","module_snapshot.xr","callable_compose_weaken.xr",
        "callable_alias_forward.xr"};
    for (uint32_t i = 0; i < sizeof(fixtures)/sizeof(fixtures[0]); ++i) {
        EffectMark baseline = effect_mark();
        XrXirArtifact *artifact = root_source(fixtures[i],XR_XIR_OK);
        const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
        XrXirDiagnostic diagnostic = {0};
        CHECK(xr_xir_compile_verify_effects_v2(&effect_context,module,
            artifact->construction,artifact->checked_effects,&diagnostic) == XR_XIR_OK);
        XrXirCheckedPacket packet = {0};
        CHECK(xr_xir_compile_checked_write(artifact,&packet,&diagnostic) == XR_XIR_OK);
        xr_xir_compile_artifact_free(artifact);
        XrXirArtifact *received = NULL;
        CHECK(xr_xir_compile_checked_read(&effect_context,packet.bytes,packet.length,&received,&diagnostic) == XR_XIR_OK);
        xr_xir_compile_checked_packet_free(&packet);
        xr_xir_compile_artifact_free(received);
        effect_mark_check(baseline);
    }
    EffectMark baseline=effect_mark();
    XrXirArtifact *rejected=root_source("callable_weaken_module_ref.xr",XR_XIR_BAD_TYPE);
    CHECK(!rejected);
    rejected=root_source("callable_weaken_strengthen.xr",XR_XIR_BAD_TYPE);
    CHECK(!rejected);
    effect_mark_check(baseline);
    printf("conversion Source: module slots, escaped NoSuspend forwarding, cold effects and module ref refusal PASS\n");
}

static void conversion_owner_failures(bool nested) {
    EffectMark baseline = effect_mark();
    attempts = 0; injected = false;
    CHECK(conversion_owner_case(nested) == XR_XIR_OK);
    size_t sites = attempts;
    effect_mark_check(baseline);
    for (size_t site = 0; site < sites; ++site) {
        attempts = 0; injected = false; fail_at = site;
        XrXirStatus status = conversion_owner_case(nested);
        if (status != XR_XIR_OUT_OF_MEMORY) fprintf(stderr,"conversion allocation%zu/%zu status%u\n",site,sites,status);
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected);
        fail_at = SIZE_MAX;
        effect_mark_check(baseline);
    }
    printf("conversion equations: %s COPY/WEAKEN/COPY reclosure and %zu allocation failures PASS\n",
        nested ? "nested" : "direct", sites);
}

static void conversion_owner_cases(void) {
    conversion_module_slots();
    conversion_owner_failures(false);
    conversion_owner_failures(true);
}

#endif // XIR_EFFECT_CONVERSION_CASES_H
