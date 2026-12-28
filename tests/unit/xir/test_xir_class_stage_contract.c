/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_class_stage_contract.c - Definition-owned constructor transactions
 *
 * KEY CONCEPT:
 *   The parent runs once and its complete prefix enters the real child places
 *   before later public-field overwrites or the single wrapper publication.
 */
#include "xir/xxir_class_stage_internal.h"
#include "types/xty_nominal.h"
#include "xir/xxir_implementation.h"
#include "xir/xxir_implementation_verify.h"
#include "xir/xxir_generic.h"
#include "base/xresource_limits.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"stage contract %d: %s\n",__LINE__,#c);exit(1);}} while(0)
#include "xir_construction_fixture.h"
enum {STAGE_BASE=XR_XIR_CONSTRUCTED_TYPE_BASE,STAGE_CHILD,STAGE_BASE_TUPLE,STAGE_CHILD_TUPLE};
enum {BASE_CTOR=2,BASE_HELPER,CHILD_CTOR,CHILD_HELPER,STAGE_ENTRY,STAGE_OTHER};
typedef struct StageFixture {
    XrXirModule module;XrXirTypes types;XrXirNominalTable nominals;
    XrXirNominalIdentity identities[2];XrXirNominalFieldIdentity fields[3];
    XrXirTypeNode nodes[4];XrXirType field_types[3],parameter;
    XrXirCallableParameter tuple[3];XrXirSourceModule modules[2];uint32_t dependency;
    XrXirFunctionIdentity declarations[9];XrXirDeclarations scope;
    XrXirFunction functions[9];XrXirBlock blocks[9],paths[4];
    XrXirInstruction instructions[9][24];uint32_t operands[9][8];
    XrXirDefaultBinding default_record;XrXirDefaultTable defaults;
    XrXirImplementationBinding witness;XrXirImplementation implementation;
    XrXirImplementationTable implementations;
    XrXirGeneric generics[9];XrXirConstraint constraint;
} StageFixture;
static void stage_function(StageFixture *f,uint32_t index,uint32_t count) {
    static const char *const names[]={"baseModule","childModule","BaseInit","BaseFields",
        "ChildInit","ChildFields","entry","ordinary","duplicate"};
    f->blocks[index]=(XrXirBlock){.count=count};
    f->functions[index]=(XrXirFunction){.name=names[index],.name_length=(uint32_t)strlen(names[index]),
        .blocks=f->blocks+index,.block_count=1,.instructions=f->instructions[index],
        .instruction_count=count,.operands=f->operands[index],.error_type=XR_XIR_NEVER};
    f->declarations[index].module=index?1:0;
}
static void stage_wrapper(StageFixture *f,uint32_t index,uint32_t helper,XrXirType type,uint32_t fields) {
    stage_function(f,index,fields+3);XrXirFunction *body=f->functions+index;
    body->parameters=&f->parameter;body->parameter_count=1;body->result=type;body->operand_count=fields+1;
    f->instructions[index][0]=(XrXirInstruction){.op=XR_XIR_CALL,.type=f->functions[helper].result,.args={0,1},.immediate=helper};
    f->operands[index][0]=0;
    for(uint32_t field=0;field<fields;++field) {
        f->instructions[index][field+1]=(XrXirInstruction){.op=XR_XIR_TUPLE_FIELD,.type=XR_XIR_I64,.args={1},.immediate=field};
        f->operands[index][field+1]=field+2;
    }
    f->instructions[index][fields+1]=(XrXirInstruction){.op=XR_XIR_CLASS_NEW,.type=type,.args={1,fields}};
    f->instructions[index][fields+2]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={fields+2}};
}
static void stage_fixture(StageFixture *f) {
    memset(f,0,sizeof(*f));f->parameter=XR_XIR_I64;
    for(uint32_t field=0;field<3;++field) {
        f->field_types[field]=XR_XIR_I64;f->tuple[field]=(XrXirCallableParameter){XR_XIR_I64,XR_PARAM_READ,0};
        f->fields[field]=(XrXirNominalFieldIdentity){{field==0?"x":field==1?"y":"z",1},XR_XIR_FIELD_MUTABLE};
    }
    f->identities[0]=(XrXirNominalIdentity){.module={"base",4},.name={"Base",4},.exported=1,
        .fields=f->fields,.field_count=2,.kind=XR_XIR_NOMINAL_CLASS,.flags=XR_XIR_NOMINAL_OPEN};
    f->identities[1]=(XrXirNominalIdentity){.module={"child",5},.name={"Child",5},.exported=1,
        .fields=f->fields,.field_count=3,.kind=XR_XIR_NOMINAL_CLASS,.parent=1};
    f->nominals=(XrXirNominalTable){.count=2,.identities=f->identities};
    f->nodes[0]=(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,.nominal={.fields=f->field_types,.field_count=2}};
    f->nodes[1]=(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=1,.fields=f->field_types,.field_count=3}};
    f->nodes[2]=(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,.parameters=f->tuple,.parameter_count=2};
    f->nodes[3]=(XrXirTypeNode){.kind=XR_XIR_TYPE_TUPLE,.parameters=f->tuple,.parameter_count=3};
    f->types=(XrXirTypes){f->nodes,4,&f->nominals,NULL};
    f->modules[0]=(XrXirSourceModule){.name="base",.name_length=4};
    f->modules[1]=(XrXirSourceModule){.name="child",.name_length=5,.dependencies=&f->dependency,.dependency_count=1,.initializer=1};
    for(uint32_t i=0;i<8;++i) {
        stage_function(f,i,1);f->instructions[i][0]=(XrXirInstruction){.op=XR_XIR_RETURN};
    }
    for(uint32_t i=BASE_CTOR;i<=CHILD_HELPER;++i) {
        f->functions[i].parameters=&f->parameter;f->functions[i].parameter_count=1;
        f->declarations[i]=(XrXirFunctionIdentity){.module=i<CHILD_CTOR?0:1,.exported=(i%2)==0,
            .nominal_owner=i<CHILD_CTOR?1:2,.member_access=(i%2)?XR_XIR_MEMBER_PRIVATE:XR_XIR_MEMBER_PUBLIC,
            .promises=XR_XIR_FUNCTION_NO_SUSPEND,.method_kind=(i%2)?XR_XIR_CONSTRUCTOR_FIELDS:XR_XIR_CONSTRUCTOR};
    }
    stage_function(f,BASE_HELPER,2);f->declarations[BASE_HELPER].module=0;
    f->functions[BASE_HELPER].parameters=&f->parameter;f->functions[BASE_HELPER].parameter_count=1;
    f->functions[BASE_HELPER].result=(XrXirType)STAGE_BASE_TUPLE;f->functions[BASE_HELPER].operand_count=2;
    f->instructions[BASE_HELPER][0]=(XrXirInstruction){.op=XR_XIR_TUPLE_NEW,.type=(XrXirType)STAGE_BASE_TUPLE,.args={0,2}};
    f->instructions[BASE_HELPER][1]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={1}};
    stage_function(f,CHILD_HELPER,17);f->functions[CHILD_HELPER].parameters=&f->parameter;
    f->functions[CHILD_HELPER].parameter_count=1;f->functions[CHILD_HELPER].result=(XrXirType)STAGE_CHILD_TUPLE;
    f->functions[CHILD_HELPER].operand_count=4;
    XrXirInstruction *ops=f->instructions[CHILD_HELPER];
    for(uint32_t i=0;i<3;++i)ops[i]=(XrXirInstruction){.op=XR_XIR_LOCAL_UNINIT,.type=XR_XIR_I64};
    ops[3]=(XrXirInstruction){.op=XR_XIR_CALL,.type=(XrXirType)STAGE_BASE_TUPLE,.args={0,1},.immediate=BASE_HELPER};
    ops[4]=(XrXirInstruction){.op=XR_XIR_TUPLE_FIELD,.type=XR_XIR_I64,.args={4}};
    ops[5]=(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.args={1,5}};
    ops[6]=(XrXirInstruction){.op=XR_XIR_TUPLE_FIELD,.type=XR_XIR_I64,.args={4},.immediate=1};
    ops[7]=(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.args={2,7}};
    ops[8]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7};
    ops[9]=(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.args={1,9}};
    ops[10]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=35};
    ops[11]=(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.args={3,11}};
    for(uint32_t i=0;i<3;++i)ops[12+i]=(XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={i+1}};
    ops[15]=(XrXirInstruction){.op=XR_XIR_TUPLE_NEW,.type=(XrXirType)STAGE_CHILD_TUPLE,.args={1,3}};
    ops[16]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={16}};
    f->operands[CHILD_HELPER][1]=13;f->operands[CHILD_HELPER][2]=14;f->operands[CHILD_HELPER][3]=15;
    stage_wrapper(f,BASE_CTOR,BASE_HELPER,(XrXirType)STAGE_BASE,2);f->declarations[BASE_CTOR].module=0;
    stage_wrapper(f,CHILD_CTOR,CHILD_HELPER,(XrXirType)STAGE_CHILD,3);
    stage_function(f,STAGE_ENTRY,4);f->functions[STAGE_ENTRY].result=XR_XIR_I64;f->functions[STAGE_ENTRY].operand_count=1;
    f->instructions[STAGE_ENTRY][0]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=42};
    f->instructions[STAGE_ENTRY][1]=(XrXirInstruction){.op=XR_XIR_CALL,.type=(XrXirType)STAGE_CHILD,.args={0,1},.immediate=CHILD_CTOR};
    f->instructions[STAGE_ENTRY][2]=(XrXirInstruction){.op=XR_XIR_CLASS_GET,.type=XR_XIR_I64,.args={1}};
    f->instructions[STAGE_ENTRY][3]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={2}};
    f->functions[STAGE_OTHER].parameters=&f->parameter;f->functions[STAGE_OTHER].parameter_count=1;
    f->scope=(XrXirDeclarations){.modules=f->modules,.module_count=2,.functions=f->declarations,.root_module=1,.entry_function=STAGE_ENTRY};
    f->module=(XrXirModule){.stage=XR_XIR_BUILT,.linkage_kind=XR_XIR_PROGRAM,.types=&f->types,
        .functions=f->functions,.function_count=8,.declarations=&f->scope};
}
static XrXirCompileContext stage_context(void) {
    XrCompileResourceLimits limits=XR_RESOURCE_DEFAULT_COMPILER_LIMITS;XrXirCompileContext context={0};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    context.limits=xr_xir_compile_default_limits();return context;
}
static XrXirStatus stage_verify(const XrXirModule *module,XrCompileRequestControl *control) {
    XrXirCompileContext context=stage_context();XirClassMethodIndex index={0};
    CHECK(xir_compile_class_method_index_prepare(&context,module,&index,NULL)==XR_XIR_OK);
    XrXirStatus status=xir_compile_class_stage_verify(&context,module,&index,control);
    xir_compile_class_method_index_free(&index);xr_compile_resources_release(context.resources);
    return status;
}
static XrXirStatus stage_call(const XrXirModule *module,uint32_t caller,uint32_t instruction) {
    XrXirCompileContext context=stage_context();XirClassMethodIndex index={0};
    CHECK(xir_compile_class_method_index_prepare(&context,module,&index,NULL)==XR_XIR_OK);
    XrXirStatus status=xir_compile_class_stage_call(&context,module,&index,caller,instruction,(XirClassStageCheck){0});
    xir_compile_class_method_index_free(&index);xr_compile_resources_release(context.resources);
    return status;
}
static void stage_expect(StageFixture *f,XrXirStatus expected) {
    unsigned char before[sizeof(*f)];memcpy(before,f,sizeof(*f));
    XrXirStatus status=stage_verify(&f->module,NULL);
    if(status!=expected)fprintf(stderr,"class stage status %u, expected %u\n",(unsigned)status,(unsigned)expected);
    CHECK(status==expected && !memcmp(before,f,sizeof(*f)));
}
/* Model two equally typed fields whose names are private to the parent.
 * Same type is not evidence that a value came from the right slot. */
static XrXirStatus stage_transfer(StageFixture *f) {
    XrXirCompileContext context=stage_context();XirClassMethodIndex index={0};
    CHECK(xir_compile_class_method_index_prepare(&context,&f->module,&index,NULL)==XR_XIR_OK);
    uint8_t uses[17]={0};
    const uint32_t hidden[]={0,1,3,4,6,12,13,15};
    for(size_t i=0;i<sizeof(hidden)/sizeof(hidden[0]);++i)uses[hidden[i]]=XIR_FIELD_NAME_REQUIRED;
    XrXirStatus status=xir_compile_class_stage_call(&context,&f->module,&index,CHILD_HELPER,3,
        (XirClassStageCheck){.transfers=uses});
    if(status==XR_XIR_OK)
        status=xir_compile_class_field_transfers(&context,&f->module,&index,CHILD_HELPER,uses,NULL);
    xir_compile_class_method_index_free(&index);xr_compile_resources_release(context.resources);
    return status;
}
static void stage_transfer_controls(void) {
    StageFixture f;stage_fixture(&f);
    XrXirInstruction *ops=f.instructions[CHILD_HELPER];
    /* The original fixture overwrites the first inherited field. */
    CHECK(stage_transfer(&f)==XR_XIR_BAD_TYPE);
    ops[9]=ops[8];
    CHECK(stage_transfer(&f)==XR_XIR_OK);
    ops[9]=(XrXirInstruction){.op=XR_XIR_RELEASE,.args={4}};
    CHECK(stage_transfer(&f)==XR_XIR_OK);
    f.operands[CHILD_HELPER][1]=14;f.operands[CHILD_HELPER][2]=13;
    CHECK(stage_transfer(&f)==XR_XIR_BAD_TYPE);
    f.operands[CHILD_HELPER][1]=13;f.operands[CHILD_HELPER][2]=14;
    ops[9]=(XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={1}};
    CHECK(stage_transfer(&f)==XR_XIR_BAD_TYPE);
    ops[9]=ops[8];ops[4].immediate=1;
    CHECK(stage_transfer(&f)==XR_XIR_BAD_STRUCTURE);
}

static void stage_refusals(void) {
    for(uint32_t kind=0;kind<20;++kind) {
        StageFixture f;stage_fixture(&f);XrXirStatus expected=XR_XIR_BAD_STRUCTURE;
        switch(kind) {
        case 0:f.declarations[CHILD_HELPER].method_kind=XR_XIR_NON_MEMBER;expected=XR_XIR_BAD_TYPE;break;
        case 1:f.declarations[BASE_HELPER].method_kind=XR_XIR_NON_MEMBER;expected=XR_XIR_BAD_TYPE;break;
        case 2:f.module.function_count=9;f.functions[8]=f.functions[CHILD_HELPER];f.declarations[8]=f.declarations[CHILD_HELPER];break;
        case 3:f.operands[BASE_CTOR][0]=1;break;
        case 4:f.instructions[CHILD_CTOR][1].immediate=1;break;
        case 5:f.operands[CHILD_CTOR][1]=3;break;
        case 6:f.instructions[CHILD_HELPER][4]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=42};break;
        case 7:f.instructions[CHILD_HELPER][5].args[0]=2;break;
        case 8:f.instructions[CHILD_HELPER][4].immediate=1;f.instructions[CHILD_HELPER][6].immediate=0;break;
        case 9:f.instructions[CHILD_HELPER][7].args[0]=1;break;
        case 10:f.instructions[CHILD_HELPER][5]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64};break;
        case 11:f.instructions[CHILD_HELPER][0]=(XrXirInstruction){.op=XR_XIR_TUPLE_NEW,.type=(XrXirType)STAGE_CHILD_TUPLE,.args={0,3}};
            f.instructions[CHILD_HELPER][1]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={1}};
            f.functions[CHILD_HELPER].instruction_count=f.blocks[CHILD_HELPER].count=2;
            memset(f.operands[CHILD_HELPER],0,sizeof(f.operands[CHILD_HELPER]));expected=XR_XIR_BAD_TYPE;break;
        case 12:f.instructions[CHILD_HELPER][17]=f.instructions[CHILD_HELPER][16];
            f.instructions[CHILD_HELPER][16]=f.instructions[CHILD_HELPER][3];
            f.functions[CHILD_HELPER].instruction_count=18;f.blocks[CHILD_HELPER].count=18;expected=XR_XIR_BAD_TYPE;break;
        /* The first of the two blocks ends without a terminator. */
        case 13:f.blocks[CHILD_HELPER].count=16;f.functions[CHILD_HELPER].block_count=2;break;
        case 14:f.declarations[BASE_CTOR].member_access=XR_XIR_MEMBER_PRIVATE;expected=XR_XIR_BAD_TYPE;break;
        case 15:f.modules[1].dependency_count=0;expected=XR_XIR_BAD_TYPE;break;
        case 16:f.scope.entry_function=BASE_HELPER;expected=XR_XIR_BAD_TYPE;break;
        case 17:f.modules[0].initializer=BASE_HELPER;expected=XR_XIR_BAD_TYPE;break;
        case 18:f.default_record.function=BASE_HELPER;f.defaults=(XrXirDefaultTable){&f.default_record,1};
            f.module.defaults=&f.defaults;expected=XR_XIR_BAD_TYPE;break;
        case 19:f.witness.function=BASE_HELPER;f.implementation.bindings=&f.witness;f.implementation.binding_count=1;
            f.implementations=(XrXirImplementationTable){&f.implementation,1};f.scope.implementations=&f.implementations;expected=XR_XIR_BAD_TYPE;break;
        }
        stage_expect(&f,expected);
    }
    static const XrXirOp uses[]={XR_XIR_CALL,XR_XIR_FUNCTION_REF,XR_XIR_GO,XR_XIR_SCOPED_GO,
        XR_XIR_GENERATOR_NEW,XR_XIR_CLASS_METHOD_REF};
    for(uint32_t i=0;i<sizeof(uses)/sizeof(*uses);++i) {
        StageFixture f;stage_fixture(&f);f.instructions[STAGE_OTHER][0]=(XrXirInstruction){
            .op=uses[i],.type=(XrXirType)STAGE_BASE_TUPLE,.args={0,1},.immediate=BASE_HELPER};
        f.instructions[STAGE_OTHER][1]=(XrXirInstruction){.op=XR_XIR_RETURN};
        f.functions[STAGE_OTHER].instruction_count=f.blocks[STAGE_OTHER].count=2;
        f.functions[STAGE_OTHER].operand_count=1;stage_expect(&f,XR_XIR_BAD_TYPE);
        CHECK(stage_call(&f.module,STAGE_OTHER,0)==XR_XIR_BAD_TYPE);
    }
}
/* The type arguments of a function belong to the calls in its body. A field
 * helper may make generic calls, but nothing in the pair is itself generic. */
static void stage_generic_calls(void) {
    for(uint32_t fn=BASE_CTOR;fn<=CHILD_HELPER;++fn) {
        bool helper=fn==BASE_HELPER || fn==CHILD_HELPER;
        StageFixture f;stage_fixture(&f);f.module.generics=f.generics;
        stage_expect(&f,XR_XIR_OK);
        f.generics[fn].arguments=&f.parameter;f.generics[fn].argument_count=1;
        stage_expect(&f,helper?XR_XIR_OK:XR_XIR_BAD_TYPE);
        if(helper)CHECK(stage_call(&f.module,fn-1,0)==XR_XIR_OK);
        f.generics[fn]=(XrXirGeneric){.constraints=&f.constraint,.parameter_count=1};
        stage_expect(&f,XR_XIR_BAD_TYPE);
    }
}
typedef struct StageCancel {uint32_t polls;} StageCancel;
static bool stage_cancel(const void *opaque) {return ++((StageCancel *)opaque)->polls==3;}
static void stage_own_fields(StageFixture *f) {
    f->parameter=XR_XIR_STRING;
    static const XrXirLiteral literal={"field",5};f->scope.literals=&literal;f->scope.literal_count=1;
    for(uint32_t i=0;i<3;++i) {f->field_types[i]=XR_XIR_STRING;f->tuple[i].type=XR_XIR_STRING;}
    for(uint32_t fn=0;fn<f->module.function_count;++fn)
        for(uint32_t i=0;i<f->functions[fn].instruction_count;++i) {
            XrXirInstruction *op=&f->instructions[fn][i];
            if(op->type==XR_XIR_I64)op->type=XR_XIR_STRING;
            if(op->op==XR_XIR_CONST_INT) {op->op=XR_XIR_CONST_STRING;op->immediate=0;}
        }
    /* Program entry keeps its integer result while the fields own Strings. */
    f->instructions[STAGE_ENTRY][3]=(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=42};
    f->instructions[STAGE_ENTRY][4]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={3}};
    f->functions[STAGE_ENTRY].instruction_count=f->blocks[STAGE_ENTRY].count=5;
}
static void stage_owned_fixture(StageFixture *f) {stage_fixture(f);stage_own_fields(f);}
static void stage_empty_and_root(void) {
    StageFixture f;stage_fixture(&f);f.module.linkage_kind=XR_XIR_LIBRARY;
    f.module.function_count=4;f.types.count=f.nominals.count=1;f.scope.entry_function=UINT32_MAX;
    f.identities[0].fields=NULL;f.identities[0].field_count=0;
    f.nodes[0].nominal.fields=NULL;f.nodes[0].nominal.field_count=0;
    f.functions[BASE_HELPER].parameters=NULL;f.functions[BASE_HELPER].parameter_count=0;
    f.functions[BASE_HELPER].result=XR_XIR_UNIT;f.functions[BASE_HELPER].operand_count=0;
    f.functions[BASE_HELPER].instruction_count=f.blocks[BASE_HELPER].count=1;
    f.instructions[BASE_HELPER][0]=(XrXirInstruction){.op=XR_XIR_RETURN};
    f.functions[BASE_CTOR].parameters=NULL;f.functions[BASE_CTOR].parameter_count=0;
    f.functions[BASE_CTOR].operand_count=0;f.functions[BASE_CTOR].instruction_count=f.blocks[BASE_CTOR].count=3;
    f.instructions[BASE_CTOR][0]=(XrXirInstruction){.op=XR_XIR_CALL,.immediate=BASE_HELPER};
    f.instructions[BASE_CTOR][1]=(XrXirInstruction){.op=XR_XIR_CLASS_NEW,.type=(XrXirType)STAGE_BASE};
    f.instructions[BASE_CTOR][2]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={1}};
    stage_expect(&f,XR_XIR_OK);
    CHECK(stage_call(&f.module,BASE_CTOR,0)==XR_XIR_OK);
    /* An empty list of fields starts at zero, also behind parameters. */
    f.functions[BASE_HELPER].parameters=f.functions[BASE_CTOR].parameters=&f.parameter;
    f.functions[BASE_HELPER].parameter_count=f.functions[BASE_CTOR].parameter_count=1;
    f.functions[BASE_CTOR].operand_count=1;f.instructions[BASE_CTOR][0].args[1]=1;
    f.instructions[BASE_CTOR][2].args[0]=2;stage_expect(&f,XR_XIR_OK);
    f.instructions[BASE_CTOR][1].args[0]=1;stage_expect(&f,XR_XIR_BAD_STRUCTURE);
    stage_fixture(&f);f.identities[1].parent=0;
    f.declarations[CHILD_HELPER]=(XrXirFunctionIdentity){.module=1};stage_function(&f,CHILD_HELPER,1);
    f.instructions[CHILD_HELPER][0]=(XrXirInstruction){.op=XR_XIR_RETURN};
    XrXirBlock blocks[]={{.count=2},{.first=2,.count=2},{.first=4,.count=2}};
    f.functions[CHILD_CTOR].blocks=blocks;f.functions[CHILD_CTOR].block_count=3;
    f.functions[CHILD_CTOR].instruction_count=6;f.functions[CHILD_CTOR].operand_count=3;
    memset(f.operands[CHILD_CTOR],0,sizeof(f.operands[CHILD_CTOR]));
    f.instructions[CHILD_CTOR][0]=(XrXirInstruction){.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL,.immediate=1};
    f.instructions[CHILD_CTOR][1]=(XrXirInstruction){.op=XR_XIR_BRANCH,.args={1},.targets={1,2}};
    f.instructions[CHILD_CTOR][2]=(XrXirInstruction){.op=XR_XIR_CLASS_NEW,.type=(XrXirType)STAGE_CHILD,.args={0,3}};
    f.instructions[CHILD_CTOR][3]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={3}};
    f.instructions[CHILD_CTOR][4]=f.instructions[CHILD_CTOR][2];
    f.instructions[CHILD_CTOR][5]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={5}};
    stage_expect(&f,XR_XIR_OK);
    /* An open leaf in a program may build its own object directly. A library
     * must also supply the verified field transaction for future children. */
    f.identities[1].flags = XR_XIR_NOMINAL_OPEN;
    stage_expect(&f, XR_XIR_OK);
    f.module.linkage_kind = XR_XIR_LIBRARY;
    f.scope.entry_function = f.scope.root_module = UINT32_MAX;
    stage_expect(&f, XR_XIR_BAD_TYPE);
    f.identities[1].flags = 0;
    stage_expect(&f, XR_XIR_OK);
    f.declarations[CHILD_CTOR].member_access = XR_XIR_MEMBER_PRIVATE;
    f.declarations[CHILD_CTOR].exported = 0;
    stage_expect(&f, XR_XIR_OK);
    f.identities[1].flags = XR_XIR_NOMINAL_OPEN;
    stage_expect(&f, XR_XIR_BAD_TYPE);
}
static void stage_transition(StageFixture *f) {
    XrXirCompileContext context=stage_context();
    XrCompileResourceStats before={0},after={0};CHECK(xr_compile_resources_stats(context.resources,&before)==XR_COMPILE_RESOURCE_OK);
    XrXirNominalDeclaration declarations[2]={0};XrXirNominalField fields[2][3]={0};
    for(uint32_t n=0;n<2;++n) {
        const XrXirNominalIdentity *identity=f->identities+n;
        declarations[n]=(XrXirNominalDeclaration){.module=identity->module,.name=identity->name,
            .exported=identity->exported,.fields=fields[n],.field_count=identity->field_count,
            .kind=identity->kind,.flags=identity->flags,.native=identity->native,.parent=identity->parent};
        for(uint32_t field=0;field<identity->field_count;++field)
            fields[n][field]=(XrXirNominalField){identity->fields[field].name,
                f->nodes[n].nominal.fields[field],identity->fields[field].flags};
    }
    XrXirNominalTable definitions={.declarations=declarations,.count=2};
    XrXirTypes types=f->types;types.nominals=&definitions;XrXirModule built=f->module;built.types=&types;
    XrXirFunction functions[9];memcpy(functions,f->functions,sizeof(functions));
    for(uint32_t fn=0;fn<built.function_count;++fn)
        if(!functions[fn].operand_count)functions[fn].operands=NULL;
    built.functions=functions;
    XrXirArtifact *checked=NULL,*closed=NULL,*lowered=NULL;XrXirDiagnostic diagnostic={0};
    XrXirStatus status=xir_fixture_check(&context,&built,&checked,&diagnostic);
    if(status!=XR_XIR_OK)fprintf(stderr,"complete class fixture status%u at %u/%u/%u\n",
        (unsigned)status,diagnostic.function,diagnostic.block,diagnostic.instruction);
    CHECK(status==XR_XIR_OK);
    CHECK(stage_verify(xr_xir_compile_artifact_module(checked),NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(checked,&closed,NULL,NULL)==XR_XIR_OK);xr_xir_compile_artifact_free(checked);
    XrXirTarget target=XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed,&target,NULL,&lowered,NULL)==XR_XIR_OK);xr_xir_compile_artifact_free(closed);
    CHECK(xr_xir_compile_artifact_module(lowered)->stage==XR_XIR_LOWERED);
    const XrXirModule *module=xr_xir_compile_artifact_module(lowered);
    CHECK(stage_verify(module,NULL)==XR_XIR_OK);
    bool attacked=false;
    for(uint32_t fn=0;fn<module->function_count;++fn) {
        const XrXirFunctionIdentity *identity=&module->declarations->functions[fn];
        if(identity->method_kind!=XR_XIR_CONSTRUCTOR_FIELDS)continue;
        const XrXirNominalTable *table=module->types->nominals;uint32_t owner=identity->nominal_owner-1;
        CHECK(owner<table->count);
        if(!(table->declarations?table->declarations[owner].parent:table->identities[owner].parent))continue;
        XrXirInstruction *ops=(XrXirInstruction *)module->functions[fn].instructions;
        for(uint32_t i=0;i<module->functions[fn].instruction_count;++i)
            if(ops[i].op==XR_XIR_PLACE_WRITE) {
                XrXirOp original=ops[i].op;ops[i].op=XR_XIR_PLACE_INIT;
                CHECK(stage_verify(module,NULL)==XR_XIR_BAD_STRUCTURE);
                ops[i].op=original;attacked=true;break;
            }
    }
    CHECK(attacked && stage_verify(module,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(lowered);
    CHECK(xr_compile_resources_stats(context.resources,&after)==XR_COMPILE_RESOURCE_OK && before.held_bytes==after.held_bytes);
    xr_compile_resources_release(context.resources);
}
/* A private instance may use only its own public source declaration. */
static void stage_specialized_receiver(const XrXirModule *original) {
    XrXirArtifact source = {.module = *original};
    source.module.stage = XR_XIR_CHECKED;
    source.module.linkage_kind = XR_XIR_PROGRAM;
    XrXirType argument = XR_XIR_I64;
    XrXirOrigin origins[] = {{.function = 0}, {.function = 1, .argument_count = 1, .arguments = &argument}};
    XrXirProvenance proof = {.kind = XR_XIR_EVIDENCE_INSTANCE, .source = &source, .origins = origins, .count = 2};
    XrXirFunctionIdentity methods[] = {original->declarations->functions[0], original->declarations->functions[1]};
    methods[1].exported = 0;
    XrXirDeclarations scope = *original->declarations;
    scope.functions = methods;
    XrXirModule instance = source.module;
    instance.declarations = &scope;
    instance.provenance = &proof;
    XrXirFunction functions[] = {original->functions[0], original->functions[1]};
    XrXirInstruction code[] = {functions[0].instructions[0], functions[0].instructions[1]};
    functions[0].instructions = code;
    uint32_t argument_value = functions[0].operands[0];
    functions[0].operands = &argument_value;
    instance.functions = functions;
    bool authorized = false;
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_OK && authorized);
    argument_value = 1;
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_BAD_STRUCTURE && !authorized);
    argument_value = original->functions[0].operands[0];
    code[0].args[0] = 1;
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_BAD_STRUCTURE && !authorized);
    code[0].args[0] = 0;
    methods[1].nominal_owner = 4;
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_BAD_STRUCTURE && !authorized);
    methods[1].nominal_owner = 3;
    methods[1].method_kind = XR_XIR_MEMBER_HELPER;
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_BAD_STRUCTURE && !authorized);
    methods[1].method_kind = XR_XIR_READ_METHOD;
    origins[1] = origins[0];
    CHECK(xir_instance_call_visibility(&instance, 0, 1, 1, &authorized) == XR_XIR_BAD_STRUCTURE && !authorized);
}

/* The caller is always a Child, but the first argument can be some other
 * subclass of Root. Only the receiver reached through Base is imported. */
static void stage_direct_receiver(const StageFixture *f, const XrXirNominalTable *table) {
    XrXirTypeNode nodes[] = {f->nodes[0], f->nodes[1], f->nodes[0], f->nodes[0]};
    nodes[2].nominal.declaration = 2;
    nodes[3].nominal.declaration = 3;
    XrXirTypes types = {nodes, 4, table, NULL};
    XrXirFunctionIdentity methods[] = {
        {.module = 1, .nominal_owner = 2, .method_kind = XR_XIR_READ_METHOD},
        {.nominal_owner = 3, .method_kind = XR_XIR_READ_METHOD, .exported = 1}};
    XrXirDeclarations scope = f->scope;
    scope.functions = methods;
    XrXirType args[] = {(XrXirType)STAGE_CHILD, (XrXirType)(STAGE_BASE + 3)};
    XrXirType root = (XrXirType)(STAGE_BASE + 2);
    uint32_t value = 2;
    XrXirInstruction code[] = {
        {.op = XR_XIR_COPY, .type = root},
        {.op = XR_XIR_CALL, .args = {0, 1}, .immediate = 1}};
    XrXirFunction functions[] = {
        {.parameters = args, .parameter_count = 2, .instructions = code,
            .instruction_count = 2, .operands = &value, .operand_count = 1},
        {.parameters = &root, .parameter_count = 1}};
    XrXirModule module = {.types = &types, .functions = functions, .function_count = 2, .declarations = &scope};
    CHECK(xir_imports_direct_call(&module, 0, 1, 1));
    stage_specialized_receiver(&module);
    code[0].args[0] = 1;
    CHECK(!xir_imports_direct_call(&module, 0, 1, 1));
    code[0].op = XR_XIR_OWNED_RETAIN;
    code[0].args[0] = 0;
    CHECK(xir_imports_direct_call(&module, 0, 1, 1));
    code[0].args[0] = value;
    CHECK(!xir_imports_direct_call(&module, 0, 1, 1));
    value = 0;
    CHECK(!xir_imports_direct_call(&module, 0, 1, 1));
}

static void stage_inherited_import(const StageFixture *f) {
    XrXirNominalIdentity types[] = {f->identities[0], f->identities[1], f->identities[0], f->identities[0]};
    types[0].parent = 3;
    types[2].name = (XrXirLiteral){"Root", 4};
    types[3].name = (XrXirLiteral){"Other", 5};
    types[3].parent = 3;
    XrXirNominalTable table = {.count = 4, .identities = types};
    stage_direct_receiver(f, &table);
    XrXirFunctionIdentity method = {.nominal_owner = 3, .exported = 1, .method_kind = XR_XIR_READ_METHOD};
    CHECK(!xr_xir_imports_callee(&f->scope, 1, &method));
    CHECK(xr_xir_imports_inherited_method(&f->scope, &table, 1, 2, &method));
    CHECK(xr_xir_imports_inherited_default(&f->scope, &table, 1, &method));
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 0, &method));
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 3, &method));
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 4, &method));
    method.nominal_owner = 4;
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 2, &method));
    CHECK(!xr_xir_imports_inherited_default(&f->scope, &table, 1, &method));
    method.nominal_owner = 3;
    types[2].exported = 0;
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 2, &method));
    CHECK(!xr_xir_imports_inherited_default(&f->scope, &table, 1, &method));
    types[2].exported = 1;
    method.exported = 0;
    method.member_access = XR_XIR_MEMBER_PROTECTED;
    method.method_kind = XR_XIR_MEMBER_HELPER;
    CHECK(!xr_xir_imports_inherited_method(&f->scope, &table, 1, 2, &method));
    CHECK(!xr_xir_imports_inherited_default(&f->scope, &table, 1, &method));
}

/* The child imports one class through a third module. It has no direct access
 * to the module that owns the class or to any of its other declarations. */
static void stage_reexport(bool transition) {
    StageFixture f;
    stage_fixture(&f);
    const uint32_t facade = 2;
    XrXirSourceModule chain[] = {f.modules[0], f.modules[1],
        {.name = "api", .name_length = 3, .dependencies = &f.dependency, .dependency_count = 1,
            .initializer = STAGE_OTHER}};
    chain[1].dependencies = &facade;
    f.declarations[STAGE_OTHER].module = facade;
    f.functions[STAGE_OTHER].parameters = NULL;
    f.functions[STAGE_OTHER].parameter_count = 0;
    f.scope.modules = chain;
    f.scope.module_count = 3;
    const XrXirLiteral names[] = {{"Base", 4}};
    f.scope.literals = names;
    f.scope.literal_count = 1;
    XrXirTypeBinding links[] = {
        {.module = facade, .role = XR_XIR_TYPE_FORWARD},
        {.module = 1, .from = facade, .role = XR_XIR_TYPE_SELECT, .upstream = 1}};
    f.scope.type_bindings[XR_XIR_BIND_NOMINAL] = (XrXirTypeBindings){links, 2};
    CHECK(!xr_xir_module_imports(&f.scope, 1, 0));
    CHECK(stage_call(&f.module, CHILD_HELPER, 3) == XR_XIR_OK);
    if (transition) stage_transition(&f);
    stage_inherited_import(&f);
    CHECK(xr_xir_imports_callee(&f.scope, 1, &f.declarations[BASE_HELPER]));
    XrXirFunctionIdentity method = f.declarations[BASE_HELPER];
    method.method_kind = XR_XIR_READ_METHOD;
    CHECK(!xr_xir_imports_callee(&f.scope, 1, &method));
    method.member_access = XR_XIR_MEMBER_PROTECTED;
    CHECK(xr_xir_imports_callee(&f.scope, 1, &method));
    method.method_kind = XR_XIR_MEMBER_HELPER;
    CHECK(!xr_xir_imports_callee(&f.scope, 1, &method));
    method.method_kind = XR_XIR_READ_METHOD;
    links[1].declaration = 1;
    CHECK(!xr_xir_imports_callee(&f.scope, 1, &method));
    CHECK(!xr_xir_imports_callee(&f.scope, 1, &f.declarations[BASE_HELPER]));
    CHECK(stage_call(&f.module, CHILD_HELPER, 3) == XR_XIR_BAD_TYPE);
}
/* A body of the child helper made of several blocks. The helper has a single
 * parameter, so a value is the index of its operation plus one. */
typedef struct StageBody {StageFixture *f;uint32_t count,operands,blocks;} StageBody;
static uint32_t stage_emit(StageBody *b,XrXirInstruction op) {
    CHECK(b->count<sizeof(b->f->instructions[0])/sizeof(op));
    b->f->instructions[CHILD_HELPER][b->count]=op;return ++b->count;
}
static uint32_t stage_operand(StageBody *b,uint32_t value) {
    CHECK(b->operands<sizeof(b->f->operands[0])/sizeof(value));
    b->f->operands[CHILD_HELPER][b->operands]=value;return b->operands++;
}
static void stage_leave(StageBody *b,XrXirInstruction end) {
    CHECK(b->blocks<sizeof(b->f->paths)/sizeof(*b->f->paths));
    const XrXirBlock *last=b->blocks?&b->f->paths[b->blocks-1]:NULL;
    uint32_t first=last?last->first+last->count:0;(void)stage_emit(b,end);
    b->f->paths[b->blocks++]=(XrXirBlock){.first=first,.count=b->count-first};
}
static void stage_jump(StageBody *b,uint32_t target) {
    stage_leave(b,(XrXirInstruction){.op=XR_XIR_JUMP,.targets={target}});
}
static void stage_branch(StageBody *b,uint32_t yes,uint32_t no) {
    uint32_t choice=stage_emit(b,(XrXirInstruction){.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL,.immediate=1});
    stage_leave(b,(XrXirInstruction){.op=XR_XIR_BRANCH,.args={choice},.targets={yes,no}});
}
static uint32_t stage_constant(StageBody *b) {
    return stage_emit(b,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=35});
}
static void stage_set(StageBody *b,uint32_t field,uint32_t value) {
    (void)stage_emit(b,(XrXirInstruction){.op=XR_XIR_PLACE_WRITE,.args={field+1,value}});
}
static void stage_places(StageBody *b) {
    for(uint32_t i=0;i<3;++i)(void)stage_emit(b,(XrXirInstruction){.op=XR_XIR_LOCAL_UNINIT,.type=XR_XIR_I64});
}
static uint32_t stage_super(StageBody *b,uint32_t argument) {
    return stage_emit(b,(XrXirInstruction){.op=XR_XIR_CALL,.type=(XrXirType)STAGE_BASE_TUPLE,
        .args={stage_operand(b,argument),1},.immediate=BASE_HELPER});
}
static void stage_accept(StageBody *b,uint32_t tuple,uint32_t field) {
    stage_set(b,field,stage_emit(b,(XrXirInstruction){.op=XR_XIR_TUPLE_FIELD,.type=XR_XIR_I64,.args={tuple},.immediate=field}));
}
static void stage_parent(StageBody *b,uint32_t argument) {
    uint32_t tuple=stage_super(b,argument);stage_accept(b,tuple,0);stage_accept(b,tuple,1);
}
static void stage_return(StageBody *b) {
    uint32_t first=b->operands;
    for(uint32_t i=0;i<3;++i)(void)stage_operand(b,
        stage_emit(b,(XrXirInstruction){.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={i+1}}));
    uint32_t tuple=stage_emit(b,(XrXirInstruction){.op=XR_XIR_TUPLE_NEW,.type=(XrXirType)STAGE_CHILD_TUPLE,.args={first,3}});
    stage_leave(b,(XrXirInstruction){.op=XR_XIR_RETURN,.args={tuple}});
}
static StageBody stage_body(StageFixture *f) {
    stage_fixture(f);memset(f->instructions[CHILD_HELPER],0,sizeof(f->instructions[CHILD_HELPER]));
    memset(f->operands[CHILD_HELPER],0,sizeof(f->operands[CHILD_HELPER]));
    return (StageBody){.f=f};
}
static void stage_seal(const StageBody *b) {
    XrXirFunction *body=&b->f->functions[CHILD_HELPER];
    body->blocks=b->f->paths;body->block_count=b->blocks;
    body->instruction_count=b->count;body->operand_count=b->operands;
}
enum {STAGE_ARMS,STAGE_RETURNS,STAGE_LOOP,STAGE_ARGUMENT,STAGE_LATER,STAGE_CANCELLED,STAGE_ACCEPTED};
/* The parent call may stand in any block that every way passes once. */
static void stage_accepted(StageFixture *f,uint32_t kind) {
    StageBody b=stage_body(f);stage_places(&b);
    switch(kind) {
    case STAGE_ARMS:stage_parent(&b,0);stage_branch(&b,1,2);
        stage_set(&b,2,stage_constant(&b));stage_jump(&b,3);
        stage_set(&b,2,stage_constant(&b));stage_jump(&b,3);
        stage_return(&b);break;
    case STAGE_RETURNS:stage_parent(&b,0);stage_set(&b,2,stage_constant(&b));stage_branch(&b,1,2);
        stage_return(&b);stage_return(&b);break;
    case STAGE_LOOP:stage_parent(&b,0);stage_set(&b,2,stage_constant(&b));stage_jump(&b,1);
        stage_set(&b,0,stage_constant(&b));stage_branch(&b,1,2);
        stage_return(&b);break;
    case STAGE_ARGUMENT: {stage_branch(&b,1,2);
        uint32_t yes=stage_constant(&b);stage_jump(&b,3);
        uint32_t no=stage_constant(&b);stage_jump(&b,3);
        uint32_t first=stage_operand(&b,1);(void)stage_operand(&b,yes);
        (void)stage_operand(&b,2);(void)stage_operand(&b,no);
        stage_parent(&b,stage_emit(&b,(XrXirInstruction){.op=XR_XIR_PHI,.type=XR_XIR_I64,.args={first,4}}));
        stage_set(&b,2,stage_constant(&b));stage_return(&b);break;}
    /* The block that defines the argument runs first and is listed last. */
    case STAGE_LATER:stage_jump(&b,2);stage_parent(&b,20);
        stage_set(&b,2,stage_constant(&b));stage_return(&b);
        while(b.count<19)(void)stage_constant(&b);
        CHECK(stage_constant(&b)==20);stage_jump(&b,1);break;
    /* A wait that is cancelled inside of the call leaves without the fields. */
    case STAGE_CANCELLED:stage_parent(&b,0);stage_set(&b,2,stage_constant(&b));stage_jump(&b,1);
        stage_return(&b);stage_leave(&b,(XrXirInstruction){.op=XR_XIR_UNWIND});
        f->paths[0].unwind=3;break;
    }
    stage_seal(&b);
}
static void stage_paths(bool artifacts) {
    for(uint32_t kind=0;kind<STAGE_ACCEPTED;++kind)for(uint32_t owned=0;owned<2;++owned) {
        StageFixture f;stage_accepted(&f,kind);if(owned)stage_own_fields(&f);
        stage_expect(&f,XR_XIR_OK);if(artifacts)stage_transition(&f);
    }
    for(uint32_t kind=0;kind<16;++kind) {
        StageFixture f;StageBody b=stage_body(&f);XrXirStatus expected=XR_XIR_BAD_TYPE;
        if(kind!=11)stage_places(&b);
        switch(kind) {
        /* One arm calls the parent, and the other goes past the call. */
        case 0:stage_branch(&b,1,2);stage_parent(&b,0);stage_set(&b,2,stage_constant(&b));
            stage_jump(&b,2);stage_return(&b);break;
        /* Each arm has a call of its own. */
        case 1:stage_branch(&b,1,2);stage_parent(&b,0);stage_jump(&b,3);
            stage_parent(&b,0);stage_jump(&b,3);stage_return(&b);break;
        /* The call is the body of a loop, whole or behind its header. */
        case 2:stage_jump(&b,1);stage_parent(&b,0);stage_branch(&b,1,2);stage_return(&b);break;
        case 3:stage_jump(&b,1);stage_branch(&b,2,3);stage_parent(&b,0);stage_jump(&b,1);stage_return(&b);break;
        case 4:stage_parent(&b,0);stage_branch(&b,0,1);stage_return(&b);break;
        /* Straight on, but twice. */
        case 5:stage_parent(&b,0);stage_jump(&b,1);stage_parent(&b,0);stage_jump(&b,2);stage_return(&b);break;
        /* A return in front of the call. */
        case 6:stage_branch(&b,1,2);stage_return(&b);stage_parent(&b,0);stage_jump(&b,3);stage_return(&b);break;
        /* No call at all. */
        case 7:stage_jump(&b,1);stage_return(&b);break;
        /* A write of a field in front of the call, in its block or before it. */
        case 8:stage_jump(&b,1);stage_set(&b,2,stage_constant(&b));stage_parent(&b,0);stage_jump(&b,2);
            stage_return(&b);expected=XR_XIR_UNSUPPORTED;break;
        case 9:stage_branch(&b,1,2);stage_set(&b,0,stage_constant(&b));stage_jump(&b,2);stage_parent(&b,0);
            stage_return(&b);expected=XR_XIR_UNSUPPORTED;break;
        /* The fields of the parent arrive in one block, behind the call. */
        case 10: {uint32_t tuple=stage_super(&b,0);stage_accept(&b,tuple,0);stage_jump(&b,1);
            stage_accept(&b,tuple,1);stage_return(&b);expected=XR_XIR_BAD_STRUCTURE;break;}
        /* The places of the fields belong to the entry block. */
        case 11:stage_jump(&b,1);stage_places(&b);stage_parent(&b,0);stage_return(&b);
            expected=XR_XIR_BAD_STRUCTURE;break;
        case 12:stage_parent(&b,0);stage_jump(&b,7);stage_return(&b);expected=XR_XIR_BAD_STRUCTURE;break;
        /* A cancelled wait in front of the call writes a field, or returns. */
        case 13:case 14:stage_jump(&b,1);stage_parent(&b,0);stage_jump(&b,2);stage_return(&b);
            if(kind==14)stage_return(&b);
            else {stage_set(&b,2,stage_constant(&b));stage_leave(&b,(XrXirInstruction){.op=XR_XIR_UNWIND});}
            f.paths[0].unwind=4;if(kind==13)expected=XR_XIR_UNSUPPORTED;break;
        /* A cancelled wait behind the call comes back to it. */
        case 15:stage_jump(&b,1);stage_parent(&b,0);stage_jump(&b,2);stage_return(&b);stage_jump(&b,1);
            f.paths[2].unwind=4;break;
        }
        stage_seal(&b);stage_expect(&f,expected);
    }
}
int main(int argc,char **argv) {
    CHECK(argc==1 || (argc==2 && !strcmp(argv[1],"--raw-only")));
    StageFixture f;stage_fixture(&f);stage_expect(&f,XR_XIR_OK);
    CHECK(stage_call(&f.module,BASE_CTOR,0)==XR_XIR_OK);
    CHECK(stage_call(&f.module,CHILD_HELPER,3)==XR_XIR_OK);
    stage_reexport(argc == 1);
    StageCancel cancel={0};XrCompileRequestControl control={0};XrCompileRequestOptions options={stage_cancel,&cancel,XR_COMPILE_DEADLINE_NONE,0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(stage_verify(&f.module,&control)==XR_XIR_CANCELLED && cancel.polls==3);
    stage_expect(&f,XR_XIR_OK);stage_refusals();stage_transfer_controls();stage_generic_calls();stage_empty_and_root();
    f.instructions[CHILD_HELPER][5].op=XR_XIR_PLACE_INIT;stage_expect(&f,XR_XIR_BAD_STRUCTURE);
    stage_fixture(&f);if(argc==1)stage_transition(&f);
    stage_owned_fixture(&f);stage_expect(&f,XR_XIR_OK);
    f.instructions[CHILD_HELPER][5].op=XR_XIR_PLACE_INIT;stage_expect(&f,XR_XIR_BAD_STRUCTURE);
    stage_owned_fixture(&f);if(argc==1)stage_transition(&f);
    stage_paths(argc==1);
    puts(argc==1?"Class field transactions: raw controls and real Check/Specialize/Lower PASS":
        "Class field transactions: raw-only controls PASS; artifact transitions NOT_RUN");
    return 0;
}
