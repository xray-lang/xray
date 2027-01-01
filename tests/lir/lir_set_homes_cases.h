/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_set_homes_cases.h - Shared Set layout and exact binding-owner projections
 */
#include "lir_set_fixture.h"
#include "lir/xlir_verify.h"
#include "lir_set_header_edge_fixture.h"
#include "lir_set_block_cell_fixture.h"
#include "lir_module_fixture.h"
/* Mode 2 releases the Cell a second time, which releases nothing. */
static void set_block_cells(void) {
    for (unsigned mode=0;mode<4;++mode) {
        unsigned invalid=mode==2 ? 0 : mode;
        SetLirFixture c=set_block_cell_fixture(mode); XrLirDiagnostic diagnostic={0};
        XrLirStatus status=xr_lir_module_finish(c.module,&diagnostic);
        if (status!=(invalid ? XR_LIR_VERIFY_ERROR : XR_LIR_OK))
            fprintf(stderr,"Set block Cell mode %u status %u: %s\n",mode,(unsigned)status,diagnostic.message);
        CHECK(status==(invalid ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
        if (invalid==1) CHECK(strstr(diagnostic.message,"reconstruction requires an empty lifetime"));
        if (invalid==3) CHECK(strstr(diagnostic.message,"use follows release"));
        if (!invalid) OK(xr_lir_verify(c.module,NULL));
        xr_lir_module_destroy(c.module);
    }
}
/* A formal borrows its Set, so an edge takes an owned copy for each block
 * parameter. The copy already lives in the home of its parameter. */
static void set_borrowed_edges(void) {
    static const char *const refused[]={NULL,NULL,"duplicates one owned reference",
        "Managed edge requires a distinct owned reference"};
    for (unsigned mode=0;mode<4;++mode) {
        SetLirFixture c=set_header_edge_fixture(mode); XrLirDiagnostic diagnostic={0};
        XrLirStatus status=xr_lir_module_finish(c.module,&diagnostic);
        if (status!=(refused[mode] ? XR_LIR_VERIFY_ERROR : XR_LIR_OK))
            fprintf(stderr,"Set Header edge mode %u status %u: %s\n",mode,(unsigned)status,diagnostic.message);
        CHECK(status==(refused[mode] ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
        if (refused[mode]) {
            CHECK(strstr(diagnostic.message,refused[mode]));
            xr_lir_module_destroy(c.module); continue;
        }
        OK(xr_lir_verify(c.module,NULL));
        XrtBillingOwner *billing=NULL; MANAGED(xrt_billing_owner_new(NULL,SIZE_MAX,&billing));
        XrLirValueLayoutKey roots[]={{XR_LIR_I64,0,0},{c.set,0,0}};
        XrLirValueLayouts *layouts=NULL; HOME(xr_lir_value_layouts_create(c.module,roots,2,billing,&layouts));
        XrLirOwnershipPlan *plan=NULL;
        const XrLirOwnershipTypeFact owned={c.set,true};
        OK(lir_ownership_plan(&(XrLirOwnershipRequest){c.module,&owned,1},&plan,NULL));
        XrLirValueHomesRequest request={c.module,c.read,layouts,plan}; XrLirValueHomes *homes=NULL;
        size_t baseline=live,baseline_bytes=home_live_bytes(); attempts=0;
        HOME(xr_lir_value_homes_create(&request,&homes)); size_t sites=attempts;
        const XrLirValueHome *formal=&homes->values[1];
        CHECK(formal->parameter==1 && formal->owner_count==1 && formal->size==sizeof(XrtManagedHeader *) &&
            formal->offset==SIZE_MAX && formal->first_owner==SIZE_MAX);
        CHECK(!homes->edge_count && !homes->transfer_count && homes->owned_frame_needed);
        // The block parameters come first, then the copies in the same order.
        for (uint32_t p=0,count=mode+1;p<count;++p) {
            const XrLirValueHome *parameter=&homes->values[2+p],*copy=&homes->values[2+count+p];
            CHECK(xr_lir_home_stationary_edge(homes,2+count+p,2+p) && copy->type==formal->type &&
                copy->first_owner==parameter->first_owner && copy->first_owner<homes->frame.slot_count &&
                homes->frame.owned_offsets[copy->first_owner]==copy->offset);
            if (p) CHECK(copy->first_owner!=homes->values[2+count].first_owner && copy->offset!=homes->values[2+count].offset);
        }
        xr_lir_value_homes_destroy(homes); homes=NULL;
        CHECK(live==baseline && home_live_bytes()==baseline_bytes);
        for (size_t n=1;n<=sites;++n) {
            attempts=0; fail_at=n;
            CHECK(xr_lir_value_homes_create(&request,&homes)==XR_LIR_VALUE_LAYOUT_OOM && !homes &&
                live==baseline && home_live_bytes()==baseline_bytes);
        }
        fail_at=SIZE_MAX; HOME(xr_lir_value_homes_create(&request,&homes));
        xr_lir_ownership_plan_destroy(plan); xr_lir_value_layouts_destroy(layouts); xr_lir_module_destroy(c.module);
        CHECK(homes->values[1].offset==SIZE_MAX && homes->values[2].offset!=SIZE_MAX);
        xr_lir_value_homes_destroy(homes); CHECK(live==baseline && home_live_bytes()==baseline_bytes);
        CHECK(xrt_billing_owner_stats(billing).blocks==1); xrt_billing_owner_drop(billing);
    }
}
static void set_owner_rejections(void) {
    for (unsigned borrowed=0;borrowed<2;++borrowed) {
        SetLirFixture c=set_fixture_module();
        XrLirType parameter=c.set; XrLirBlock block={0};
        XrLirFunctionSpec spec={.name="invalid_set",.name_length=11,.parameters=borrowed?&parameter:NULL,
            .parameter_count=borrowed?1u:0u,.result=borrowed?c.set:XR_LIR_I64};
        c.entry=set_fixture_function(&c,&spec,&block); XrLirValue value={0};
        if (borrowed) OK(xr_lir_function_parameter(c.module,c.entry,0,&value));
        else {
            value=set_fixture_new(&c,block);
            set_fixture_effect(block,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1});
            value=set_fixture_length(&c,block,value);
        }
        set_fixture_return(block,value); XrLirDiagnostic diagnostic={0};
        CHECK(xr_lir_module_finish(c.module,&diagnostic)==XR_LIR_VERIFY_ERROR);
        CHECK(!strcmp(diagnostic.message,borrowed ? "Managed transfer requires an owned reference" :
            "Managed use follows release or precedes ownership"));
        xr_lir_module_destroy(c.module);
    }
}
static void set_homes(void) {
    set_block_cells();
    set_borrowed_edges();
    set_owner_rejections();
    for (unsigned state=0;state<2;++state) {
        SetLirFixture c=set_lir_fixture(state!=0); OK(xr_lir_module_finish(c.module,NULL));
        XrtBillingOwner *billing=NULL; MANAGED(xrt_billing_owner_new(NULL,SIZE_MAX,&billing));
        XrLirValueLayoutKey roots[]={{XR_LIR_UNIT,0,0},{XR_LIR_I64,0,0},{c.set,0,0}};
        XrLirValueLayouts *layouts=NULL; HOME(xr_lir_value_layouts_create(c.module,roots,3,billing,&layouts));
        const XrtValuePlan *set=NULL; uint32_t set_id=0; XrtValuePlanSpec spec;
        HOME(xr_lir_value_layouts_lookup(layouts,roots[2],&set,&set_id)); MANAGED(xrt_value_plan_view(set,&spec));
        CHECK(spec.kind==XRT_VALUE_SET && spec.size==8 && spec.alignment==8 && spec.owned_count==1 && !spec.owned_offsets[0]);
        XrLirOwnershipPlan *ownership=NULL;
        const XrLirOwnershipTypeFact owned={c.set,true};
        OK(lir_ownership_plan(&(XrLirOwnershipRequest){c.module,&owned,1},&ownership,NULL));
        XrLirFunction functions[]={c.make,c.read,c.write,c.entry};
        for (size_t f=0;f<4;++f) {
            XrLirValueHomesRequest request={c.module,functions[f],layouts,ownership}; XrLirValueHomes *homes=NULL;
            attempts=0; HOME(xr_lir_value_homes_create(&request,&homes)); size_t allocations=attempts;
            if (functions[f].id==c.read.id) {
                CHECK(!homes->owned_frame_needed && !homes->frame.slot_count && !homes->workspace_count);
                const XrLirValueHome *formal=&homes->values[1];
                CHECK(formal->parameter==1 && formal->type==set_id && formal->offset==SIZE_MAX);
            } else if (functions[f].id==c.write.id) {
                CHECK(homes->bindings && homes->bindings[1].kind==XR_LIR_HOME_BINDING_PARAMETER &&
                    homes->bindings[1].parameter==1 && homes->bindings[1].type==set_id &&
                    homes->bindings[1].offset==SIZE_MAX && homes->bindings[1].first_owner==SIZE_MAX);
                CHECK(!homes->workspace_count && !homes->owned_frame_needed && !homes->frame.slot_count);
                bool actual=false;
                for (size_t e=0;e<homes->event_count;++e) {
                    const XrLirHomeEvent *event=&homes->events[e];
                    if (event->kind!=XR_LIR_OWNERSHIP_MAP_OPERATION) continue;
                    CHECK(event->operation==XR_LIR_MAP_OP_SET && event->source==1 && homes->bindings[event->source].type==set_id);
                    actual=true;
                }
                CHECK(actual);
            } else if (functions[f].id==c.entry.id) {
                CHECK(homes->bindings && homes->bindings[c.binding.id].type==set_id);
                CHECK(homes->bindings[c.binding.id].kind==(state ? XR_LIR_HOME_BINDING_STATE_BORROW : XR_LIR_HOME_BINDING_LOCAL));
                CHECK(!state || (homes->bindings[c.binding.id].source==c.reference.id &&
                    homes->bindings[c.binding.id].offset==SIZE_MAX));
            }
            xr_lir_value_homes_destroy(homes); homes=NULL; CHECK(!live);
            for (size_t allowed=1;allowed<=allocations;++allowed) {
                attempts=0; fail_at=allowed;
                CHECK(xr_lir_value_homes_create(&request,&homes)==XR_LIR_VALUE_LAYOUT_OOM && !homes && !live);
            }
            fail_at=SIZE_MAX;
        }
        xr_lir_ownership_plan_destroy(ownership); xr_lir_value_layouts_destroy(layouts); xr_lir_module_destroy(c.module);
        CHECK(xrt_billing_owner_stats(billing).blocks==1); xrt_billing_owner_drop(billing);
    }
}
