/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_set_header_edge_fixture.h - READ formal copies into real selected-edge owners
 */
#ifndef LIR_SET_HEADER_EDGE_FIXTURE_H
#define LIR_SET_HEADER_EDGE_FIXTURE_H
#include "lir_set_fixture.h"

/* Modes zero and one copy the READ formal once for each block parameter and
 * return 3 and 4. Mode two gives one owned reference to both parameters and
 * mode three gives the borrowed formal itself; neither passes verification. */
static SetLirFixture set_header_edge_fixture(unsigned mode) {
    SetLirFixture c=set_fixture_module();
    XrLirBlock entry={0},join={0}; XrLirType parameter=c.set;
    XrLirFunctionSpec spec={.name="copy_set_formal",.name_length=15,
        .parameters=&parameter,.parameter_count=1,.result=XR_LIR_I64};
    c.read=set_fixture_function(&c,&spec,&entry); XrLirValue formal={0};
    OK(xr_lir_function_parameter(c.module,c.read,0,&formal));
    XrLirType types[]={c.set,c.set}; uint32_t count=mode==1 || mode==2?2u:1u;
    OK(xr_lir_add_block(c.module,c.read,types,count,&join));
    XrLirValue sources[]={formal,formal};
    for (uint32_t p=0;p<count && mode!=3;++p)
        sources[p]=p && mode==2 ? sources[0] : set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_VALUE_RETAIN,
            .type=c.set,.operands=&formal,.operand_count=1});
    OK(xr_lir_set_terminator(c.module,entry,&(XrLirInstruction){.op=XR_LIR_BR,
        .type=XR_LIR_UNIT,.edges={{join,sources,count}},.edge_count=1}));
    XrLirValue selected[2]={{0}};
    for (uint32_t p=0;p<count;++p) OK(xr_lir_block_parameter(c.module,join,p,&selected[p]));
    XrLirValue cell=set_fixture_value(join,(XrLirInstruction){.op=XR_LIR_CELL_NEW,
        .type=c.set_ref,.operands=&selected[0],.operand_count=1});
    set_fixture_effect(join,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&selected[0],.operand_count=1});
    XrLirValue key=set_fixture_value(join,(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=8});
    set_fixture_add(&c,join,cell,key);
    XrLirValue snapshot=set_fixture_value(join,(XrLirInstruction){.op=XR_LIR_CELL_READ,
        .type=c.set,.operands=&cell,.operand_count=1});
    XrLirValue length=set_fixture_length(&c,join,snapshot);
    set_fixture_effect(join,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&snapshot,.operand_count=1});
    set_fixture_effect(join,(XrLirInstruction){.op=XR_LIR_VALUE_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1});
    if (count==2) {
        XrLirValue old=set_fixture_length(&c,join,selected[1]);
        set_fixture_effect(join,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
            .operands=&selected[1],.operand_count=1});
        XrLirValue add[]={length,old};
        length=set_fixture_value(join,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=add,.operand_count=2});
    }
    set_fixture_return(join,length);
    spec=(XrLirFunctionSpec){.name="set_header_edge_root",.name_length=20,.result=XR_LIR_I64};
    c.entry=set_fixture_function(&c,&spec,&entry);
    XrLirValue empty=set_fixture_new(&c,entry);
    cell=set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_CELL_NEW,
        .type=c.set_ref,.operands=&empty,.operand_count=1});
    set_fixture_effect(entry,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&empty,.operand_count=1});
    key=set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=7});
    set_fixture_add(&c,entry,cell,key);
    snapshot=set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_CELL_READ,
        .type=c.set,.operands=&cell,.operand_count=1});
    set_fixture_effect(entry,(XrLirInstruction){.op=XR_LIR_VALUE_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1});
    length=set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_I64,
        .callee=c.read,.operands=&snapshot,.operand_count=1});
    XrLirValue old=set_fixture_length(&c,entry,snapshot);
    set_fixture_effect(entry,(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&snapshot,.operand_count=1});
    XrLirValue add[]={length,old};
    length=set_fixture_value(entry,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=add,.operand_count=2});
    set_fixture_return(entry,length); return c;
}
#endif // LIR_SET_HEADER_EDGE_FIXTURE_H
