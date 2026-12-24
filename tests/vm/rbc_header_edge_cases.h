/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * rbc_header_edge_cases.h - Owner-only edges keep the ordinary place transaction
 */
#ifndef RBC_HEADER_EDGE_CASES_H
#define RBC_HEADER_EDGE_CASES_H
typedef struct HeaderEdgeCase {
    XrRbcProgram *program;
    const XrRbcModule *module;
    XrtBillingOwner *billing;
    XrtManagedRoot *root;
    XrtBackingTypes types;
    RbcValueActivation activation;
    XrRbcStack stack;
    RbcValueEdgeBuilder builder;
    XrLirHomeTransfer transfer;
    XrtPlaceEdge edges[2];
    RbcValuePublication publications[2];
    uint8_t snapshots[32];
    uint64_t expected_result;
} HeaderEdgeCase;

static XrRbcProgram *header_edge_program(unsigned kind,bool merge,bool flipped) {
    bool tagged=kind!=0,mixed=kind>=2,reverse=kind==3;
    CArrayFixture c={0}; OK(xr_lir_module_create(NULL,&c.module));
    XrLirType type=XR_LIR_STRING;
    if (tagged) OK(xr_lir_nullable_type(c.module,XR_LIR_STRING,&type));
    XrLirFunction root=test_function(c.module,"header_edge",NULL,0,XR_LIR_I64);
    unsigned width=mixed ? 2u : 1u;
    XrLirType types[4]={mixed && !reverse ? XR_LIR_STRING : type,reverse ? XR_LIR_STRING : type};
    for (unsigned i=0; i<width; ++i) types[width+i]=types[i];
    XrLirBlock entry=test_block(c.module,root,NULL,0);
    XrLirBlock join=test_block(c.module,root,types,merge ? 2u*width : width);
    OK(xr_lir_set_entry(c.module,root,entry));
    XrLirFunction make=test_text_function(c.module,"header_edge_text",1234);
    // Both owners coexist. Swapping the pairs on one successor prevents
    // either from sharing a slot with its receiver.
    XrLirValue forward[4]={0},swap[4]={0};
    for (unsigned i=0; i<(merge ? 2u : 1u); ++i) {
        XrLirFunction producer=i ? test_text_function(c.module,"header_edge_other",56789) : make;
        XrLirValue text=test_text_call(c.module,entry,producer),source=text;
        if (tagged) {
            source=ca_value(&c,entry,XR_LIR_NULLABLE_SOME,type,&text,1);
            if (!mixed) ca_effect(&c,entry,XR_LIR_STRING_DROP,text);
        }
        forward[i*width]=mixed && !reverse ? text : source;
        if (mixed) forward[i*width+1]=reverse ? text : source;
    }
    if (merge) {
        for (unsigned i=0; i<2u*width; ++i) swap[i]=forward[(i+width)%(2u*width)];
        XrLirValue condition=test_constant(c.module,entry,XR_LIR_I1,!flipped);
        OK(xr_lir_set_terminator(c.module,entry,&(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
            .operands=&condition,.operand_count=1,.edge_count=2,
            .edges={{join,forward,2u*width},{join,swap,2u*width}}}));
        for (unsigned i=width; i<2u*width; ++i) {
            XrLirValue extra={0};
            OK(xr_lir_block_parameter(c.module,join,i,&extra));
            ca_effect(&c,join,types[i]==XR_LIR_STRING ? XR_LIR_STRING_DROP : XR_LIR_VALUE_DROP,extra);
        }
    } else {
        OK(xr_lir_set_terminator(c.module,entry,&(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,
            .edge_count=1,.edges={{join,forward,width}}}));
    }
    XrLirValue incoming={0};
    OK(xr_lir_block_parameter(c.module,join,mixed && !reverse ? 1u : 0u,&incoming));
    XrLirValue text=incoming;
    if (tagged) {
        text=ca_value(&c,join,XR_LIR_NULLABLE_UNWRAP,XR_LIR_STRING,&incoming,1);
        ca_effect(&c,join,XR_LIR_VALUE_DROP,incoming);
    }
    XrLirValue length=ca_value(&c,join,XR_LIR_STRING_LEN,XR_LIR_I64,&text,1);
    ca_effect(&c,join,XR_LIR_STRING_DROP,text);
    if (mixed) {
        OK(xr_lir_block_parameter(c.module,join,reverse ? 1u : 0u,&incoming));
        XrLirValue other=ca_value(&c,join,XR_LIR_STRING_LEN,XR_LIR_I64,&incoming,1);
        ca_effect(&c,join,XR_LIR_STRING_DROP,incoming); length=ca_binary(&c,join,XR_LIR_ADD,length,other);
    }
    ca_return(&c,join,length);
    OK(xr_lir_module_finish(c.module,NULL));
    XrRbcProgram *program=NULL;
    CHECK(xr_rbc_compile(c.module,root,&program,NULL)==XR_RBC_COMPILE_OK && program);
    xr_lir_module_destroy(c.module); return program;
}
static void header_edge_case_begin(HeaderEdgeCase *c,unsigned kind) {
    *c=(HeaderEdgeCase){.expected_result=kind>=2 ? 8u : 4u}; c->program=header_edge_program(kind,true,false);
    c->module=xr_rbc_program_view(c->program);
    const XrRbcValueCode *code=xr_rbc_module_value_code(c->module,0);
    CHECK(code && code->homes && code->homes->edge_count==2 && code->homes->transfer_count==(kind>=2 ? 8u : 4u));
    for (size_t i=0; i<code->homes->transfer_count; ++i) {
        const XrLirHomeTransfer *t=&code->homes->transfers[i];
        CHECK(t->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE);
        CHECK(code->homes->values[t->source].first_owner!=code->homes->values[t->target].first_owner);
    }
    c->transfer=code->homes->transfers[code->homes->edges[0].first+(kind==3 ? 1u : 0u)];
    CHECK(c->transfer.transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE);
    CHECK(xrt_billing_owner_new(NULL,SIZE_MAX,&c->billing)==XRT_MANAGED_OK);
    CHECK(xrt_backing_types_init(c->billing,&c->types)==XRT_MANAGED_OK);
    CHECK(xrt_managed_root_new(c->billing,&c->root)==XRT_MANAGED_OK);
    XrtManagedFrameLocations locations={0};
    CHECK(xrt_managed_frame_enter_locations(c->root,&code->homes->frame,&locations)==XRT_MANAGED_OK);
    XrtManagedFrame *frame=locations.frame;
    c->activation=(RbcValueActivation){.code=code,.image=xr_rbc_module_value_image(c->module),
        .frame=frame,.payload=locations.payload,.frame_locations=locations,
        .owned_code=xr_rbc_module_code_owner(c->module)!=NULL,.places=code->places,
        .edges=c->edges,.edge_capacity=2,.publications=c->publications,
        .publication_capacity=2,.snapshots=c->snapshots,.snapshot_capacity=sizeof(c->snapshots)};
    const XrLirValueHome *source=&code->homes->values[c->transfer.source],*target=&code->homes->values[c->transfer.target];
    CHECK(source->owner_count==1 && target->owner_count==1 && source->size==target->size);
    CHECK((target->byte_count!=0)==(kind==1) && source->size<=sizeof(c->snapshots));
    CHECK(SLOT_INTO(frame, source->first_owner, xrt_string_backing_create(&c->types,"next",4,0, &slot_out))==XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, target->first_owner, xrt_string_backing_create(&c->types,"old",3,0, &slot_out))==XRT_MANAGED_OK);
    if (kind==1) { c->activation.payload[source->offset]=1; c->activation.payload[target->offset]=1; }
}
static XrtManagedStatus header_edge_build(HeaderEdgeCase *c,XrLirOwnershipTransferMode mode) {
    c->activation.publication_count=0; memset(c->snapshots,0xa5,sizeof(c->snapshots));
    c->builder=(RbcValueEdgeBuilder){.module=c->module,.stack=&c->stack,.activation=&c->activation};
    return rbc_value_edge_pair(&c->builder,c->transfer.source,c->transfer.target,mode,&c->transfer);
}
static XrtManagedStatus header_edge_apply(HeaderEdgeCase *c,XrLirOwnershipTransferMode mode) {
    XrtManagedStatus status=header_edge_build(c,mode);
    XrtPlacePublication publication={rbc_value_publication,&c->activation};
    return status==XRT_MANAGED_OK ? xrt_place_edge_transfer(c->edges,c->builder.owners,&publication) : status;
}
static void header_edge_run(HeaderEdgeCase *c) {
    XrRbcExecution *execution=NULL;
    CHECK(xr_rbc_program_prepare(c->program,NULL,0,&execution)==XR_RBC_OK);
    xr_rbc_program_destroy(c->program);
    XrRbcOutcome *outcome=xr_rbc_execution_run(execution); uint64_t result=0;
    CHECK(outcome && xr_rbc_outcome_status(outcome)==XR_RBC_OK && xr_rbc_outcome_bits(outcome,&result) && result==c->expected_result);
    xr_rbc_execution_free(&execution); xr_rbc_outcome_free(&outcome); CHECK(!tracked_live);
}
static void header_edge_case_end(HeaderEdgeCase *c) {
    CHECK(xrt_managed_root_destroy(&c->root)==XRT_MANAGED_OK);
    xrt_backing_types_drop(&c->types);
    CHECK(xrt_billing_owner_stats(c->billing).blocks==1); xrt_billing_owner_drop(c->billing);
    header_edge_run(c);
}
static void header_only_edge_failures(void) {
    for (unsigned kind=0; kind<4; ++kind) {
        HeaderEdgeCase one={.program=header_edge_program(kind,false,false),.expected_result=kind>=2 ? 8u : 4u};
        const XrRbcValueCode *code=xr_rbc_module_value_code(xr_rbc_program_view(one.program),0);
        CHECK(code && code->homes && !code->homes->edge_count && !code->homes->transfer_count);
        header_edge_run(&one);
        HeaderEdgeCase swapped={.program=header_edge_program(kind,true,true),.expected_result=kind>=2 ? 10u : 5u};
        header_edge_run(&swapped);
    }
    HeaderEdgeCase c; header_edge_case_begin(&c,false);
    const XrLirValueHomes *homes=c.activation.code->homes;
    const XrLirValueHome *source=&homes->values[c.transfer.source],*target=&homes->values[c.transfer.target];
    c.activation.snapshot_capacity=sizeof(XrtManagedHeader *)-1;
    CHECK(header_edge_build(&c,XR_LIR_OWNERSHIP_TRANSFER_MOVE)==XRT_MANAGED_ARGUMENT);
    c.activation.snapshot_capacity=sizeof(c.snapshots); c.activation.publication_capacity=0;
    CHECK(header_edge_build(&c,XR_LIR_OWNERSHIP_TRANSFER_MOVE)==XRT_MANAGED_ARGUMENT);
    c.activation.publication_capacity=1;
    CHECK(header_edge_build(&c,XR_LIR_OWNERSHIP_TRANSFER_MOVE)==XRT_MANAGED_OK);
    CHECK(rbc_value_edge_pair(&c.builder,c.transfer.source,c.transfer.target,
        XR_LIR_OWNERSHIP_TRANSFER_MOVE,&c.transfer)==XRT_MANAGED_ARGUMENT);
    c.activation.publication_capacity=2;
    CHECK(header_edge_build(&c,XR_LIR_OWNERSHIP_TRANSFER_COPY)==XRT_MANAGED_OK);
    CHECK(c.activation.publication_count==0 && c.builder.rows==1 && c.builder.bytes==source->size);
    for (size_t n=0;n<sizeof(c.snapshots);++n) CHECK(c.snapshots[n]==0xa5);
    XrtManagedSlotLocation from,to;
    CHECK(xrt_managed_slot_location(c.activation.frame,source->first_owner,&from)==XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_location(c.activation.frame,target->first_owner,&to)==XRT_MANAGED_OK);
    XrtManagedHeader *old=*to.owner,*value=*from.owner;
    const XrtManagedHeader *borrowed=NULL;
    CHECK(rbc_value_header(&c.activation,c.transfer.source,&borrowed)==XRT_MANAGED_OK && borrowed==value);
    atomic_store(&value->references,INT32_MAX);
    CHECK(header_edge_apply(&c,XR_LIR_OWNERSHIP_TRANSFER_COPY)==XRT_MANAGED_REFCOUNT);
    CHECK(*from.owner==value && *to.owner==old);
    atomic_store(&value->references,1);
    borrowed=NULL;
    CHECK(xrt_managed_slot_drop(c.activation.frame,source->first_owner)==XRT_MANAGED_OK);
    CHECK(!*from.owner && *to.owner==old);
    /* The place stays, and an empty slot is refused instead of read as a value. */
    CHECK(rbc_value_header(&c.activation,c.transfer.source,&borrowed)==XRT_MANAGED_ARGUMENT && !borrowed);
    CHECK(SLOT_INTO(c.activation.frame, source->first_owner, xrt_string_backing_create(&c.types,"next",4,0, &slot_out))==XRT_MANAGED_OK);
    value=*from.owner;
    CHECK(header_edge_apply(&c,XR_LIR_OWNERSHIP_TRANSFER_MOVE)==XRT_MANAGED_OK);
    CHECK(*to.owner==value && !*from.owner && xr_signed_rc_read(&value->references)==1);
    CHECK(c.activation.publication_count==0);
    header_edge_case_end(&c);
}
static void tagged_edge_keeps_publication(void) {
    HeaderEdgeCase c; header_edge_case_begin(&c,true);
    const XrLirValueHomes *homes=c.activation.code->homes;
    const XrLirValueHome *source=&homes->values[c.transfer.source],*target=&homes->values[c.transfer.target];
    CHECK(header_edge_apply(&c,XR_LIR_OWNERSHIP_TRANSFER_MOVE)==XRT_MANAGED_OK);
    CHECK(c.activation.publication_count==1 && c.builder.rows==1 && c.builder.bytes==source->size);
    CHECK(c.activation.payload[source->offset]==0 && c.activation.payload[target->offset]==1);
    XrtManagedHeader *owner=NULL;
    CHECK(xrt_managed_slot_borrow(c.activation.frame,target->first_owner,&owner)==XRT_MANAGED_OK && owner);
    CHECK(((XrtStringBacking *)owner)->length==4 && xr_signed_rc_read(&owner->references)==1);
    header_edge_case_end(&c);
}
static XrtManagedStatus mixed_edge_build(HeaderEdgeCase *c,XrLirHomeTransfer tagged,bool reverse) {
    c->activation.publication_count=0; memset(c->snapshots,0xa5,sizeof(c->snapshots));
    c->builder=(RbcValueEdgeBuilder){.module=c->module,.stack=&c->stack,.activation=&c->activation};
    XrLirHomeTransfer first=reverse ? tagged : c->transfer,second=reverse ? c->transfer : tagged;
    XrtManagedStatus status=rbc_value_edge_pair(&c->builder,first.source,first.target,first.transfer_mode,&first);
    return status==XRT_MANAGED_OK ? rbc_value_edge_pair(&c->builder,second.source,second.target,
        second.transfer_mode,&second) : status;
}
static void mixed_edge_publication_order(bool reverse) {
    HeaderEdgeCase c; header_edge_case_begin(&c,reverse ? 3u : 2u);
    const XrLirValueHomes *homes=c.activation.code->homes;
    XrLirHomeTransfer tagged=homes->transfers[homes->edges[0].first+(reverse ? 0u : 1u)];
    const XrLirValueHome *source=&homes->values[tagged.source],*target=&homes->values[tagged.target];
    CHECK(source->byte_count && target->byte_count);
    CHECK(SLOT_INTO(c.activation.frame, source->first_owner, xrt_string_backing_create(&c.types,"next",4,0, &slot_out))==XRT_MANAGED_OK);
    CHECK(SLOT_INTO(c.activation.frame, target->first_owner, xrt_string_backing_create(&c.types,"old",3,0, &slot_out))==XRT_MANAGED_OK);
    c.activation.payload[source->offset]=1; c.activation.payload[target->offset]=0;
    c.activation.publication_capacity=1;
    CHECK(mixed_edge_build(&c,tagged,reverse)==XRT_MANAGED_ARGUMENT);
    CHECK(c.activation.publication_count==(reverse ? 1u : 0u));
    c.activation.publication_capacity=2;
    size_t skipped=c.activation.code->homes->values[c.transfer.source].size;
    c.activation.snapshot_capacity=skipped+source->size-1;
    CHECK(mixed_edge_build(&c,tagged,reverse)==XRT_MANAGED_ARGUMENT);
    CHECK(c.activation.publication_count==(reverse ? 1u : 0u));
    c.activation.snapshot_capacity=sizeof(c.snapshots);
    CHECK(mixed_edge_build(&c,tagged,reverse)==XRT_MANAGED_OK);
    CHECK(c.builder.rows==2 && c.activation.publication_count==1 && c.builder.bytes==skipped+source->size);
    CHECK(c.publications[0].snapshot==c.snapshots+(reverse ? 0 : skipped));
    for (size_t n=0;n<skipped;++n) CHECK(c.snapshots[(reverse ? source->size : 0)+n]==0xa5);
    XrtPlacePublication publication={rbc_value_publication,&c.activation};
    CHECK(xrt_place_edge_transfer(c.edges,c.builder.owners,&publication)==XRT_MANAGED_OK);
    CHECK(c.activation.payload[source->offset]==0 && c.activation.payload[target->offset]==1);
    header_edge_case_end(&c);
}
#endif // RBC_HEADER_EDGE_CASES_H
