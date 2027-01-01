/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "lir/xlir_verify.h"
#include "lir_module_fixture.h"

/* A Cell is an owner in its block, and a captured one is only lent to the
 * function that reads it. */
enum {
    CELL_HOMES_VALID, CELL_DROPPED_BEFORE_EDGE, CELL_READ_AFTER_EDGE, CELL_DROPPED_UNDER_BORROW,
    CELL_TWICE_ON_EDGE, CELL_NEVER_DROPPED, CELL_FORMAL_ON_EDGE, CELL_FORMAL_DROPPED, CELL_HOMES_CASES
};
typedef struct CellHomesFixture {
    CArrayFixture c;
    XrLirType cell, payload;
    XrLirFunction function, target;
    XrLirValue source, first, second, reference;
} CellHomesFixture;
static XrLirValue cell_homes_read(CellHomesFixture *f, XrLirBlock block, XrLirValue cell) {
    XrLirValue result = ca_value(&f->c,block,XR_LIR_CELL_READ,f->payload,&cell,1);
    if (f->payload == XR_LIR_MAP_STRING_I64) ca_effect(&f->c,block,XR_LIR_MAP_DROP,result);
    return result;
}
static CellHomesFixture cell_homes_fixture(bool map, unsigned scenario) {
    CellHomesFixture f = {.payload=map ? XR_LIR_MAP_STRING_I64 : XR_LIR_I64};
    OK(xr_lir_module_create(NULL,&f.c.module));
    if (map) OK(xr_lir_map_catalog_install(f.c.module,false,false,false,false,false));
    OK(xr_lir_cell_type(f.c.module,(XrLirCellType){f.payload,0},&f.cell));
    XrLirType signature = 0, parameters[] = {f.cell,f.cell};
    OK(xr_lir_callable_type(f.c.module,&(XrLirCallableType){.result=XR_LIR_I64},&signature));
    OK(xr_lir_declare_function(f.c.module,&(XrLirFunctionSpec){.name="borrow_cell",.name_length=11,
        .parameters=&f.cell,.parameter_count=1,.result=XR_LIR_I64},&f.target));
    OK(xr_lir_set_closure_target(f.c.module,f.target,(XrLirClosureTarget){.callable=signature, .capture_count=1}));
    OK(xr_lir_define_function(f.c.module,f.target));
    XrLirBlock body = {0}, joined = {0}; XrLirValue formal = {0};
    OK(xr_lir_add_block(f.c.module,f.target,NULL,0,&body)); OK(xr_lir_set_entry(f.c.module,f.target,body));
    OK(xr_lir_add_block(f.c.module,f.target,parameters,2,&joined));
    OK(xr_lir_function_parameter(f.c.module,f.target,0,&formal));
    XrLirValue kept[] = {ca_value(&f.c,body,XR_LIR_VALUE_RETAIN,f.cell,&formal,1),
        scenario == CELL_FORMAL_ON_EDGE ? formal : ca_value(&f.c,body,XR_LIR_VALUE_RETAIN,f.cell,&formal,1)};
    (void)cell_homes_read(&f,body,kept[0]);
    if (scenario == CELL_FORMAL_DROPPED) ca_effect(&f.c,body,XR_LIR_VALUE_DROP,formal);
    XrLirInstruction jump = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.edges={{joined,kept,2}}};
    OK(xr_lir_set_terminator(f.c.module,body,&jump));
    XrLirValue answer = cell_homes_read(&f,joined,formal);
    for (uint32_t n = 0; n < 2; ++n) {
        XrLirValue received = {0}; OK(xr_lir_block_parameter(f.c.module,joined,n,&received));
        answer = cell_homes_read(&f,joined,received);
        ca_effect(&f.c,joined,XR_LIR_VALUE_DROP,received);
    }
    if (map) answer = ca_constant(&f.c,joined,42);
    ca_return(&f.c,joined,answer);
    OK(xr_lir_declare_function(f.c.module,&(XrLirFunctionSpec){.name="cells",.name_length=5,.result=XR_LIR_I64},&f.function));
    OK(xr_lir_define_function(f.c.module,f.function));
    XrLirBlock entry = {0}, join = {0};
    OK(xr_lir_add_block(f.c.module,f.function,NULL,0,&entry)); OK(xr_lir_set_entry(f.c.module,f.function,entry));
    OK(xr_lir_add_block(f.c.module,f.function,parameters,2,&join));
    OK(xr_lir_block_parameter(f.c.module,join,0,&f.first)); OK(xr_lir_block_parameter(f.c.module,join,1,&f.second));
    XrLirValue seed = map ? role(&f.c,entry,XR_LIR_MAP_OP_NEW,XR_LIR_MAP_STRING_I64,NULL,0) : ca_constant(&f.c,entry,42);
    f.source = ca_value(&f.c,entry,XR_LIR_CELL_NEW,f.cell,&seed,1);
    if (map) ca_effect(&f.c,entry,XR_LIR_MAP_DROP,seed);
    XrLirValue arguments[] = {f.source,scenario == CELL_TWICE_ON_EDGE ? f.source :
        ca_value(&f.c,entry,XR_LIR_VALUE_RETAIN,f.cell,&f.source,1)};
    if (scenario == CELL_DROPPED_BEFORE_EDGE) ca_effect(&f.c,entry,XR_LIR_VALUE_DROP,f.source);
    jump.edges[0] = (XrLirEdge){join,arguments,2};
    OK(xr_lir_set_terminator(f.c.module,entry,&jump));
    if (scenario == CELL_READ_AFTER_EDGE) (void)cell_homes_read(&f,join,f.source);
    answer = cell_homes_read(&f,join,f.first); (void)cell_homes_read(&f,join,f.second);
    XrLirValue replacement = map ? role(&f.c,join,XR_LIR_MAP_OP_NEW,XR_LIR_MAP_STRING_I64,NULL,0) : ca_constant(&f.c,join,43);
    XrLirValue write[] = {f.first,replacement};
    OK(xr_lir_emit_effect(f.c.module,join,&(XrLirInstruction){.op=XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,.operands=write,.operand_count=2}));
    bool dropped = map && scenario == CELL_DROPPED_UNDER_BORROW;
    if (map) {
        ca_effect(&f.c,join,XR_LIR_MAP_DROP,replacement);
        f.reference = ca_value(&f.c,join,XR_LIR_MAP_BORROW,XR_LIR_MAP_STRING_I64_REF,&f.first,1);
        if (dropped) ca_effect(&f.c,join,XR_LIR_VALUE_DROP,f.first);
        XrLirValue key = ca_text(&f.c,join,"x",1), value = ca_constant(&f.c,join,7), args[] = {f.reference,key,value};
        (void)role(&f.c,join,XR_LIR_MAP_OP_SET,XR_LIR_UNIT,args,3); ca_effect(&f.c,join,XR_LIR_STRING_DROP,key);
        answer = ca_constant(&f.c,join,42);
    }
    if (scenario != CELL_NEVER_DROPPED) ca_effect(&f.c,join,XR_LIR_VALUE_DROP,f.second);
    if (!dropped) ca_effect(&f.c,join,XR_LIR_VALUE_DROP,f.first);
    ca_return(&f.c,join,answer);
    return f;
}
static void cell_homes_projection(bool map) {
    CellHomesFixture f = cell_homes_fixture(map,CELL_HOMES_VALID); OK(xr_lir_module_finish(f.c.module,NULL));
    XrtBillingOwner *billing = NULL; MANAGED(xrt_billing_owner_new(NULL,SIZE_MAX,&billing));
    XrLirValueLayoutKey roots[] = {{f.cell,0,0},{XR_LIR_I64,0,0},{XR_LIR_UNIT,0,0},{XR_LIR_STRING,0,0}};
    XrLirValueLayouts *set = NULL;
    HOME(xr_lir_value_layouts_create(f.c.module,roots,4,billing,&set));
    const XrLirOwnershipTypeFact *types = NULL; uint32_t type_count = 0;
    HOME(xr_lir_value_layouts_ownership(set,&types,&type_count)); CHECK(type_count == 1 && types[0].has_owned);
    XrLirOwnershipPlan *plan = NULL;
    OK(lir_ownership_plan(&(XrLirOwnershipRequest){f.c.module,types,type_count},&plan,NULL));
    XrLirValueHomes *homes = NULL, *formals = NULL;
    XrLirValueHomesRequest request = {f.c.module,f.function,set,plan};
    attempts = 0; HOME(xr_lir_value_homes_create(&request,&homes)); size_t total = attempts;
    xr_lir_value_homes_destroy(homes); homes = NULL; CHECK(!live);
    for (size_t n = 1; n <= total; ++n) {
        attempts = 0; fail_at = n;
        CHECK(xr_lir_value_homes_create(&request,&homes) == XR_LIR_VALUE_LAYOUT_OOM && !homes && !live);
    }
    fail_at = SIZE_MAX; HOME(xr_lir_value_homes_create(&request,&homes));
    HOME(xr_lir_value_homes_create(&(XrLirValueHomesRequest){f.c.module,f.target,set,plan},&formals));
    CHECK(!(homes->unmodeled & XR_LIR_OWNERSHIP_UNMODELED_CELL) && homes->values[f.source.id].owner_count == 1);
    const XrLirValueHome *formal = &formals->values[1];
    CHECK(formal->parameter == 1 && formal->cell_payload_type && !formal->owner_count &&
        formal->offset == SIZE_MAX && formal->first_owner == SIZE_MAX && formal->byte_count == 1 &&
        formals->bytes[formal->first_bytes].offset == 0 && formals->bytes[formal->first_bytes].size == sizeof(void *));
    for (unsigned side = 0; side < 2; ++side) {
        const XrLirValueHomes *rows = side ? formals : homes;
        CHECK(rows->transfer_count == 2 && rows->transfers[0].source != rows->transfers[1].source);
        for (size_t t = 0; t < 2; ++t) {
            const XrLirHomeTransfer *edge = &rows->transfers[t];
            CHECK(edge->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE && edge->borrowed_owner_workspace == SIZE_MAX);
            CHECK(rows->values[edge->source].owner_count == 1 && rows->values[edge->target].owner_count == 1 &&
                rows->values[edge->target].first_owner != SIZE_MAX);
        }
    }
    if (map) {
        const XrLirHomeBinding *ref = &homes->bindings[f.reference.id];
        CHECK(ref->kind == XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW && ref->source == f.first.id &&
            ref->type == homes->values[f.first.id].cell_payload_type && ref->offset == SIZE_MAX && ref->first_owner == SIZE_MAX);
    }
    xr_lir_module_destroy(f.c.module); xr_lir_ownership_plan_destroy(plan); xr_lir_value_layouts_destroy(set);
    xr_lir_value_homes_destroy(formals); xr_lir_value_homes_destroy(homes); CHECK(!live);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1); xrt_billing_owner_drop(billing);
}
/* An environment on the heap shares the Cell. One in the frame keeps bytes
 * only, so it cannot name an owner that its block can still release. */
static void cell_homes_capture(void) {
    for (unsigned scenario = 0; scenario < 2; ++scenario) {
        CArrayFixture c = {0}; XrLirType cell = 0, callable = 0;
        OK(xr_lir_module_create(NULL,&c.module));
        OK(xr_lir_cell_type(c.module,(XrLirCellType){XR_LIR_I64,0},&cell));
        OK(xr_lir_callable_type(c.module,&(XrLirCallableType){.result=XR_LIR_I64},&callable));
        XrLirFunction target = {0}, root = {0}; XrLirBlock block = {0}; XrLirValue formal = {0};
        OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="read",.name_length=4,
            .parameters=&cell,.parameter_count=1,.result=XR_LIR_I64},&target));
        OK(xr_lir_set_closure_target(c.module,target,(XrLirClosureTarget){.callable=callable, .capture_count=1}));
        OK(xr_lir_define_function(c.module,target));
        OK(xr_lir_add_block(c.module,target,NULL,0,&block)); OK(xr_lir_set_entry(c.module,target,block));
        OK(xr_lir_function_parameter(c.module,target,0,&formal));
        ca_return(&c,block,ca_value(&c,block,XR_LIR_CELL_READ,XR_LIR_I64,&formal,1));
        OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="root",.name_length=4,.result=XR_LIR_I64},&root));
        OK(xr_lir_define_function(c.module,root));
        OK(xr_lir_add_block(c.module,root,NULL,0,&block)); OK(xr_lir_set_entry(c.module,root,block));
        XrLirValue seed = ca_constant(&c,block,42), local = ca_value(&c,block,XR_LIR_CELL_NEW,cell,&seed,1), function = {0};
        XrLirStatus made = xr_lir_emit_value(c.module,block,&(XrLirInstruction){.op=XR_LIR_FUNCTION_REF,.type=callable,
            .callee=target,.operands=&local,.operand_count=1,.bits=scenario ? XR_LIR_CLOSURE_FRAME : XR_LIR_CLOSURE_OWNED},&function);
        CHECK((made == XR_LIR_OK) == !scenario);
        if (scenario) { xr_lir_module_destroy(c.module); continue; }
        ca_effect(&c,block,XR_LIR_VALUE_DROP,local);
        XrLirValue answer = ca_value(&c,block,XR_LIR_CALL_INDIRECT,XR_LIR_I64,&function,1);
        ca_effect(&c,block,XR_LIR_VALUE_DROP,function);
        ca_return(&c,block,answer);
        OK(xr_lir_module_finish(c.module,NULL));
        xr_lir_module_destroy(c.module);
    }
}
static void cell_homes(void) {
    static const char *const refused[CELL_HOMES_CASES] = {
        [CELL_DROPPED_BEFORE_EDGE]="Managed edge requires a distinct owned reference",
        [CELL_READ_AFTER_EDGE]="Managed use follows release or precedes ownership",
        [CELL_DROPPED_UNDER_BORROW]="Map reference outlives its Cell",
        [CELL_TWICE_ON_EDGE]="Managed edge duplicates one owned reference",
        [CELL_NEVER_DROPPED]="Managed owner requires release or result transfer",
        [CELL_FORMAL_ON_EDGE]="Managed edge requires a distinct owned reference",
        [CELL_FORMAL_DROPPED]="Managed transfer requires an owned reference",
    };
    cell_homes_projection(false); cell_homes_projection(true);
    cell_homes_capture();
    for (unsigned scenario = 1; scenario < CELL_HOMES_CASES; ++scenario) {
        CellHomesFixture f = cell_homes_fixture(scenario == CELL_DROPPED_UNDER_BORROW,scenario);
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(f.c.module,&diagnostic);
        if (status != XR_LIR_VERIFY_ERROR || strcmp(diagnostic.message,refused[scenario]))
            fprintf(stderr,"Cell scenario %u: status %u function %u block %u instruction %u: %s; expected: %s\n",
                scenario,(unsigned)status,diagnostic.function,diagnostic.block,diagnostic.instruction,
                diagnostic.message,refused[scenario]);
        CHECK(status == XR_LIR_VERIFY_ERROR && !strcmp(diagnostic.message,refused[scenario]));
        xr_lir_module_destroy(f.c.module);
    }
}
