/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_local_error_atom_cases.h - Function-local tails and request ownership
 */
#ifndef XIR_LOCAL_ERROR_ATOM_CASES_H
#define XIR_LOCAL_ERROR_ATOM_CASES_H
static void local_error_atom_layout(void) {
    XrXirType first=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE,second=(XrXirType)(first+1);
    XrXirType parameter=(XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    XrXirNominalIdentity ids[]={{.kind=XR_XIR_NOMINAL_ENUM,.variant_count=65},
        {.kind=XR_XIR_NOMINAL_ENUM,.variant_count=2}};
    XrXirNominalTable table={.identities=ids,.count=2};
    XrXirTypeNode original={.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=0}};
    XrXirTypes base={.nodes=&original,.count=1,.nominals=&table};
    XrXirGeneric generic={0};
    XrXirModule module={.types=&base,.generics=&generic};
    XrXirCallableParameter members[]={{.type=first},{.type=second}};
    XrXirTypeNode extended[]={original,{.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=1}},
        {.kind=XR_XIR_TYPE_UNION,.parameters=members,.parameter_count=2}};
    LocalErrorAtoms scratch={0};
    for (unsigned step=0;step<4;++step) {
        LocalErrorCfg cfg={.memory=&effect_context,.input=&module,
            .terms={.types=base,.remaining=&effect_context}};
        /* Simulate a moving EffectTerms array for one function. Later binders
         * must reuse that tail without keeping the substituted enum. */
        if (step==1) { cfg.terms.types.nodes=extended;cfg.terms.types.count=3; }
        generic.parameter_count=step==1 || step==2?2u:0u;
        if (step==1) {
            LocalErrorAtom *saved=scratch.items;
            EffectMark mark=effect_mark();
            uint64_t held=effect_stats(&effect_context).held_bytes;
            CHECK(saved && scratch.capacity==65);
            fail_at=attempts;injected=false;
            CHECK(local_error_storage(&cfg,&scratch)==XR_XIR_OUT_OF_MEMORY && injected);
            fail_at=SIZE_MAX;injected=false;
            CHECK(!cfg.atoms && scratch.items==saved && scratch.capacity==65 && scratch.prefix_count==65);
            CHECK(saved[64].type==first && saved[64].variant==64);
            effect_mark_check(mark);
            CHECK(effect_stats(&effect_context).held_bytes==held);
        }
        CHECK(local_error_storage(&cfg,&scratch)==XR_XIR_OK);
        uint32_t enums=step==1?67u:65u;
        CHECK(cfg.atom_count==enums+generic.parameter_count && cfg.words==2);
        for (uint32_t a=0;a<cfg.atom_count;++a) {
            XrXirType type=a<65?first:a<enums?second:(XrXirType)(parameter+(a-enums));
            CHECK(cfg.atoms[a].type==type);
            CHECK(cfg.atoms[a].variant==(a<65?a:a<enums?a-65:UINT32_MAX));
        }
        XrXirType bounds[]={first,parameter,XR_XIR_ERROR,XR_XIR_NEVER,second,(XrXirType)(first+2)};
        for (unsigned b=0;b<(step==1?6u:4u);++b) {
            uint64_t actual[2]={0},expected[2]={0};
            local_error_type(&cfg,bounds[b],actual);
            if (bounds[b]==XR_XIR_ERROR) expected[0]=1;
            else for (uint32_t a=0;a<cfg.atom_count;++a)
                if (xr_xir_error_bound_accepts(&cfg.terms.types,cfg.atoms[a].type,bounds[b]))
                    expected[(a+1)/64]|=UINT64_C(1)<<((a+1)%64);
            CHECK(!memcmp(actual,expected,sizeof(actual)));
        }
        local_error_free(&cfg);
    }
    xr_compile_resources_free(scratch.items);
    scratch=(LocalErrorAtoms){0};
    ids[0].variant_count=UINT32_MAX;
    LocalErrorCfg overflow={.memory=&effect_context,.input=&module,.terms={.types=base}};
    CHECK(local_error_storage(&overflow,&scratch)==XR_XIR_OVERFLOW && !scratch.items);
}
static void local_error_atom_cases(void) {
    EffectMark mark=effect_mark();
    local_error_atom_layout();
    effect_mark_check(mark);
    XrXirType first=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE,second=(XrXirType)(first+1);
    XrXirType params[]={first,(XrXirType)XR_XIR_TYPE_PARAMETER_BASE,second,first};
    XrXirNominalDeclaration declarations[]={{.kind=XR_XIR_NOMINAL_ENUM,.variant_count=65},
        {.kind=XR_XIR_NOMINAL_ENUM,.variant_count=2}};
    XrXirNominalTable table={.declarations=declarations,.count=2};
    XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=0}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=1}}};
    XrXirTypes types={.nodes=nodes,.count=2,.nominals=&table};
    XrXirGeneric generics[4]={{0},{.parameter_count=1}};
    XrXirInstruction op={.op=XR_XIR_THROW,.args={0}};
    XrXirBlock block={.count=1};
    XrXirFunction functions[4];
    for (uint32_t i=0;i<4;++i)
        functions[i]=(XrXirFunction){.parameter_count=1,.parameters=&params[i],.result=XR_XIR_UNIT,
            .error_type=params[i],.instructions=&op,.instruction_count=1,.blocks=&block,.block_count=1};
    XrXirModule module={.types=&types,.functions=functions,.function_count=4,.generics=generics};
    XrXirDiagnostic diagnostic={0};
    functions[2].error_type=first;
    CHECK(xir_compile_local_errors_verify(&effect_context,&module,&diagnostic)==XR_XIR_BAD_TYPE);
    CHECK(diagnostic.function==2 && diagnostic.block==0 && diagnostic.instruction==0);
    functions[2].error_type=second;
    effect_mark_check(mark);
    for (unsigned reach=0;reach<2;++reach) {
        uint8_t reachable=0;
        attempts=0;
        CHECK((reach?xir_compile_local_error_reachability(&effect_context,&module,0,&reachable,1):
            xir_compile_local_errors_verify(&effect_context,&module,NULL))==XR_XIR_OK);
        CHECK(!reach || reachable==1);
        effect_mark_check(mark);
        size_t sites=attempts;
        CHECK(sites);
        for (size_t site=0;site<sites;site=fault_point_next(site,sites)) {
            attempts=0;fail_at=site;injected=false;reachable=42;
            XrXirStatus status=reach?xir_compile_local_error_reachability(&effect_context,&module,0,&reachable,1):
                xir_compile_local_errors_verify(&effect_context,&module,NULL);
            CHECK(status==XR_XIR_OUT_OF_MEMORY && injected && reachable==42);
            effect_mark_check(mark);
            CHECK(effect_stats(&effect_context).held_bytes==effect_baseline.held_bytes);
        }
        fail_at=SIZE_MAX;injected=false;
    }
    uint64_t peak=0;
    for (unsigned run=0;run<3;++run) {
        XrCompileResourceLimits caps=run?(XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE,
            run==1?peak-1:peak,true}:effect_caps();
        XrXirCompileContext owner=effect_owner_new(caps);
        uint64_t before=effect_stats(&owner).held_bytes;
        XrXirStatus status=xir_compile_local_errors_verify(&owner,&module,NULL);
        CHECK(status==(run==1?XR_XIR_MEMORY_LIMIT:XR_XIR_OK));
        if (!run) { peak=effect_stats(&owner).peak_bytes;CHECK(peak>before); }
        effect_owner_free(&owner,before);
        effect_mark_check(mark);
    }
}
#endif
