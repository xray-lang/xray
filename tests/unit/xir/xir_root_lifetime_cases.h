/* Copyright (c) 2026 Xinglei Xu. MIT License. */
/* Each function lends one integer to the same call, from a root of its own class. */
static void root_lifetime_classes(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("root_lifetimes.xr", XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const struct { const char *name; XrXirLifetime lifetime; } cases[] = {
        {"lifetimeModule", XR_XIR_LIFETIME_STATIC}, {"lifetimeObject", XR_XIR_LIFETIME_LONG},
        {"lifetimeLent", XR_XIR_LIFETIME_TASK}, {"lifetimeLocal", XR_XIR_LIFETIME_ACTIVATION}};
    for (unsigned n = 0; n < sizeof(cases) / sizeof(cases[0]); ++n) {
        const XrXirFunction *body = &module->functions[root_find(module, cases[n].name)];
        unsigned calls = 0;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_CALL || op->args[1] != 1) continue;
            uint32_t value = body->operands[op->args[0]];
            if (value >= body->parameter_count &&
                body->instructions[value - body->parameter_count].op == XR_XIR_PLACE_BORROW)
                value = xr_xir_path_root(body, body->instructions[value - body->parameter_count].args[0]);
            CHECK(xr_xir_root_lifetime(module->types, body, value) == cases[n].lifetime);
            ++calls;
        }
        CHECK(calls == 1);
    }
    const XrXirFunction *local = &module->functions[root_find(module, "lifetimeLocal")];
    CHECK(xr_xir_root_lifetime(module->types, local, 0) == XR_XIR_LIFETIME_ACTIVATION);
    xr_xir_compile_artifact_free(artifact);
    effect_mark_check(baseline);
}
