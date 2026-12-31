/* Copyright (c) 2026 Xinglei Xu. MIT License. */
static void closure_placement_source_expectations(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XirClosurePlacement *rows = NULL;
    uint32_t count = 0;
    CHECK(xr_xir_compile_closure_placements(artifact, &rows, &count) == XR_XIR_OK && count && rows);
    const char *names[] = {"placementLocal", "placementReturn", "placementNested", "placementChoose",
        "placementStore", "placementLoop", "placementLoopLocal"};
    const bool owned[] = {false, true, false, false, true, true, false};
    for (unsigned n = 0; n < 7; ++n) {
        uint32_t function = root_find(module, names[n]), constructors = 0;
        const XrXirFunction *body = &module->functions[function];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (body->instructions[i].op != XR_XIR_FUNCTION_REF || !body->instructions[i].args[1]) continue;
            XrXirLifetime lifetime = XR_XIR_LIFETIME_UNRESOLVED;
            CHECK(xr_xir_compile_closure_placement(artifact, function, body->parameter_count + i, &lifetime) == XR_XIR_OK);
            if (lifetime != (owned[n] ? XR_XIR_LIFETIME_LONG : XR_XIR_LIFETIME_ACTIVATION))
                fprintf(stderr, "placement %s i%u lifetime%u\n", names[n], i, (unsigned)lifetime);
            CHECK(lifetime == (owned[n] ? XR_XIR_LIFETIME_LONG : XR_XIR_LIFETIME_ACTIVATION));
            if (n == 5) {
                bool historical = false;
                for (uint32_t p = 0; p < count; ++p)
                    if (rows[p].function == function && rows[p].value == body->parameter_count + i)
                        historical |= (rows[p].ages & 2u) != 0;
                CHECK(historical);
            }
            ++constructors;
        }
        CHECK(constructors);
    }
}

static XrXirStatus closure_placement_receive_case(const XrXirArtifact *artifact) {
    const XrXirEffects *effects = artifact->program_final ? artifact->program_final : artifact->checked_effects;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const XirRestrictionView *input = &roots->restrictions.view;
    EffectCheckRestrictions received = {0};
    XrXirStatus status = effect_check_restrictions_copy(&effect_context, roots, input, &received);
    if (status == XR_XIR_OK) {
        CHECK(received.view.placement_count == input->placement_count);
        CHECK(received.view.placements != input->placements);
        for (uint32_t i = 0; i < input->placement_count; ++i) {
            const XirClosurePlacement *source = &input->placements[i];
            const XirClosurePlacement *copy = &received.view.placements[i];
            CHECK(xir_closure_placement_compare(source, copy) == 0);
            CHECK(source->ages == copy->ages && source->remainder == copy->remainder &&
                source->lifetime == copy->lifetime);
        }
    }
    effect_check_restrictions_clear(&received);
    return status;
}

static void closure_placement_receiving_boundaries(const XrXirArtifact *artifact) {
    const XrXirEffects *effects = artifact->program_final ? artifact->program_final : artifact->checked_effects;
    const EffectCheckedRoots *roots = effects->checked_roots;
    XirRestrictionView input = roots->restrictions.view;
    CHECK(input.placement_count);
    uint32_t observed = 0;
    while (observed < input.placement_count && input.placements[observed].constructor_call == UINT32_MAX) ++observed;
    CHECK(observed < input.placement_count);
    XirClosurePlacement row = input.placements[observed], original = row;
    input.placements = &row;
    input.placement_count = 1;
    EffectMark retained = effect_mark();
    EffectCheckRestrictions received = {0};
    CHECK(effect_check_restrictions_copy(&effect_context, roots, &input, &received) == XR_XIR_OK);
    row.lifetime = XR_XIR_LIFETIME_UNRESOLVED;
    CHECK(received.view.placements[0].lifetime == original.lifetime);
    effect_check_restrictions_clear(&received);
    effect_mark_check(retained);
    XirStorageFlowView storage = {0};
    CHECK(xir_storage_flow_view(roots->storage, &storage) == XR_XIR_OK);
    uint32_t unrelated = 0;
    while (unrelated < storage.application_count &&
        storage.applications[unrelated].target == original.caller_instance &&
        storage.applications[unrelated].declaration == original.function) ++unrelated;
    CHECK(unrelated < storage.application_count);
    for (unsigned variant = 0; variant < 13; ++variant) {
        row = original;
        switch (variant) {
        case 0: row.function = roots->templates; break;
        case 1: row.value = roots->function[row.function].values; break;
        case 2: row.ages = 4; break;
        case 3: row.remainder = 16; break;
        case 4: row.lifetime = XR_XIR_LIFETIME_STATIC; break;
        case 5: row.lifetime = XR_XIR_LIFETIME_ACTIVATION; row.ages = 2; break;
        case 6: row.lifetime = XR_XIR_LIFETIME_ACTIVATION; row.environment = XIR_EXECUTION_UNKNOWN_ENVIRONMENT; break;
        case 7: row.constructor_call = roots->calls; break;
        case 8: row.caller_instance = roots->functions; break;
        case 9: row.entry_context = storage.application_count; break;
        case 10: row.environment = unrelated; break;
        case 11: row.constructor_call = UINT32_MAX; break;
        default: row.caller_instance = (row.caller_instance + 1) % roots->functions; break;
        }
        CHECK(effect_check_restrictions_copy(&effect_context, roots, &input, &received) == XR_XIR_BAD_STRUCTURE);
        effect_check_restrictions_clear(&received);
        effect_mark_check(retained);
    }
}

/* One call observes both a local and a published closure. Reusing a
 * published closure must not extend the lifetime of the other argument. */
static void closure_publication_points(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("closure_publications.xr", XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirEffects *effects = artifact->program_final ? artifact->program_final : artifact->checked_effects;
    const EffectCheckedRoots *roots = effects->checked_roots;
    const uint32_t f = root_find(module, "publish"), invoke = root_find(module, "invoke");
    const XrXirFunction *body = &module->functions[f];
    XirRestrictionView view = roots->restrictions.view;
    uint32_t constructors = 0, calls = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_FUNCTION_REF && op->args[1]) {
            XrXirLifetime lifetime;
            CHECK(xr_xir_compile_closure_placement(artifact, f, body->parameter_count + i, &lifetime) == XR_XIR_OK);
            CHECK(lifetime == (constructors ? XR_XIR_LIFETIME_LONG : XR_XIR_LIFETIME_ACTIVATION));
            ++constructors;
        }
        if (op->op != XR_XIR_CALL || op->immediate != invoke) continue;
        CHECK(op->args[1] == 3);
        ++calls;
        const uint32_t *arguments = &body->operands[op->args[0]];
        XirRestrictionPoint pair[2] = {{0}};
        uint32_t matched = 0, count = 0;
        for (uint32_t p = 0; p < view.point_count; ++p) {
            XirRestrictionPoint point = view.points[p];
            if (point.function != f || point.instruction != i) continue;
            CHECK(point.carrier < view.functions[f].value_count);
            CHECK(point.formula == view.functions[f].intrinsic[point.carrier]);
            if (count < 2) pair[count] = point;
            for (uint32_t a = 0; a < 3; ++a)
                if (point.value == arguments[a]) matched |= 1u << a;
            ++count;
        }
        CHECK(matched == 7 && count >= 2 && pair[0].value < pair[1].value);
        /* The receiver checks order and uniqueness independently. */
        XirRestrictionView input = view;
        input.points = pair;
        input.point_count = 2;
        EffectCheckRestrictions copy = {0};
        CHECK(effect_check_restrictions_copy(&effect_context, roots, &input, &copy) == XR_XIR_OK);
        effect_check_restrictions_clear(&copy);
        XirRestrictionPoint first = pair[0];
        pair[0] = pair[1];
        for (unsigned variant = 0; variant < 2; ++variant) {
            if (variant) pair[1] = first;
            CHECK(effect_check_restrictions_copy(&effect_context, roots, &input, &copy) == XR_XIR_BAD_STRUCTURE);
            effect_check_restrictions_clear(&copy);
        }
    }
    CHECK(constructors == 2 && calls == 1);
    xr_xir_compile_artifact_free(artifact);
    CHECK(!root_source_expect("closure_publish_borrow.xr", XR_XIR_BAD_TYPE,
        "E0398: parameter 'second' cannot escape through an escaping parameter. Declare 'second: escaping fn(...)'"));
    effect_mark_check(baseline);
}

static void closure_placement_ownership(void) {
    closure_publication_points();
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("closure_placements.xr", XR_XIR_OK);
    closure_placement_source_expectations(artifact);
    closure_placement_receiving_boundaries(artifact);
    EffectMark retained = effect_mark();
    attempts = 0; injected = false;
    CHECK(closure_placement_receive_case(artifact) == XR_XIR_OK);
    size_t sites = attempts;
    effect_mark_check(retained);
    for (size_t point = 0; point < sites; point = fault_point_next(point, sites)) {
        attempts = 0; injected = false; fail_at = point;
        CHECK(closure_placement_receive_case(artifact) == XR_XIR_OUT_OF_MEMORY && injected);
        fail_at = SIZE_MAX;
        effect_mark_check(retained);
    }
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(artifact, &packet, NULL) == XR_XIR_OK);
    XrXirArtifact *specialized = NULL;
    CHECK(xr_xir_compile_specialize(artifact, &specialized, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(artifact);
    artifact = NULL;
    const XrXirModule *closed = xr_xir_compile_artifact_module(specialized);
    uint32_t constructors = 0;
    for (uint32_t f = 0; f < closed->function_count; ++f) {
        const XrXirFunction *body = &closed->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (body->instructions[i].op != XR_XIR_FUNCTION_REF) continue;
            XrXirLifetime lifetime = XR_XIR_LIFETIME_UNRESOLVED;
            CHECK(xr_xir_compile_closure_placement(specialized, f, body->parameter_count + i, &lifetime) == XR_XIR_OK);
            ++constructors;
        }
    }
    CHECK(constructors);
    xr_xir_compile_artifact_free(specialized);
    CHECK(xr_xir_compile_checked_read(&effect_context, packet.bytes, packet.length, &artifact, NULL) == XR_XIR_OK);
    closure_placement_source_expectations(artifact);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(artifact);
    effect_mark_check(baseline);
    printf("Closure placement: publication, local/conditional/nested contexts, cold Checked and %zu failures PASS\n", sites);
}
