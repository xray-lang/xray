/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_constructor_group_cases.h - Constructor ownership across declaration groups
 */
#ifndef XIR_CONSTRUCTOR_GROUP_CASES_H
#define XIR_CONSTRUCTOR_GROUP_CASES_H
#include "xir/xxir_construction_internal.h"

static void constructor_group_cases(void) {
    enum { COUNT=130 };
    XrXirNominalDeclaration owners[COUNT]={0};
    XrXirNominalTable table={.declarations=owners,.count=COUNT};
    XrXirTypeNode node={.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=64}};
    XrXirTypes types={.nodes=&node,.count=1,.nominals=&table};
    XrXirConstructionRow rows[COUNT]={0};
    uint32_t kinds[COUNT]={0};
    XrXirConstruction facts={.context=*suite_context,.rows=rows,.kinds=kinds,.count=COUNT};
    XrXirFunctionIdentity ids[10]={0};
    XrXirFunction functions[10]={0};
    XrXirSourceModule scope={.name="owner",.name_length=5};
    XrXirDeclarations declarations={.modules=&scope,.module_count=1,.functions=ids};
    XrXirModule module={.stage=XR_XIR_BUILT,.types=&types,.functions=functions,
        .function_count=10,.declarations=&declarations};
    XrCompileResourceStats before=consumer_context_stats(suite_context);
    for (uint32_t n=0;n<COUNT;++n)
        owners[n]=(XrXirNominalDeclaration){.kind=XR_XIR_NOMINAL_STRUCT,.module={"owner",5}};
    /* Names and signatures are checked separately. These probes exercise
     * the per-owner constructor relation on the actual construction rows. */
    uint32_t selected[]={129,64,0,127,62,128,63,65};
    for (uint32_t i=0;i<8;++i) {
        ids[i+1]=(XrXirFunctionIdentity){.nominal_owner=selected[i]+1,.method_kind=XR_XIR_CONSTRUCTOR};
        owners[selected[i]].flags=XR_XIR_NOMINAL_MODULE_LITERAL;
    }
    for (uint32_t i=0;i<8;++i) {
        CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
        ids[9]=ids[i+1];
        CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
        ids[9].method_kind=XR_XIR_MEMBER_HELPER;
        CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
        owners[selected[i]].flags=0;
        CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
        owners[selected[i]].flags=XR_XIR_NOMINAL_MODULE_LITERAL;
    }
    /* Invalid owners cannot supply a missing constructor via wraparound. */
    uint32_t invalid[]={0,COUNT+1u,UINT32_MAX};
    for (size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
        ids[2].nominal_owner=invalid[i];
        CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    }
    ids[2].nominal_owner=65;
    owners[64].flags=0;
    rows[64].default_initializer=3;
    functions[2].result=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
    rows[64].default_initializer=2;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    rows[64].default_initializer=3;
    ids[9]=ids[2];
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    /* An invalid default must win over duplicates at the same or later row. */
    functions[2].result=XR_XIR_I64;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_TYPE);
    ids[9]=ids[8];
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_TYPE);
    functions[2].result=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirNominalField field={.name={"x",1},.type=XR_XIR_I64};
    uint32_t target=UINT32_MAX;
    owners[64].fields=&field;owners[64].field_count=1;
    rows[64].field_initializers=&target;rows[64].field_count=1;
    ids[9]=(XrXirFunctionIdentity){0};
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    target=0;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
    unsigned polls=0;
    XrCompileRequestOptions options={.cancel_poll=cancel_import_search,.cancel_context=&polls};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xir_construction_verify(suite_context,&module,&facts,&control)==XR_XIR_CANCELLED && polls==2);

    XrXirProvenance instance={.kind=XR_XIR_EVIDENCE_INSTANCE};
    module.provenance=&instance;ids[9]=ids[2];
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STAGE);
    rows[64].default_initializer=0;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
    module.provenance=NULL;declarations.functions=NULL;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    module.declarations=NULL;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_BAD_STRUCTURE);
    for (uint32_t n=0;n<COUNT;++n) owners[n].flags=0;
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
    table=(XrXirNominalTable){0};
    facts=(XrXirConstruction){.context=*suite_context};
    CHECK(xir_construction_verify(suite_context,&module,&facts,NULL)==XR_XIR_OK);
    CHECK(consumer_context_stats(suite_context).held_bytes==before.held_bytes);
}
#endif
