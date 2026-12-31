#include "xir_construction_fixture.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_callable_bound_fixture.h - Function types with real bodies behind them
 */
#ifndef XIR_CALLABLE_BOUND_FIXTURE_H
#define XIR_CALLABLE_BOUND_FIXTURE_H
/* Types 0 to 5 are a sendable, a main, a plain, a pinned, a never waiting and
 * a waiting function. Functions 6 to 9, 12 and 13 call one of each, function 10
 * passes its own on to 9, and 11 calls a known function through a plain type.
 * Function 14 calls one through the type of a function that may wait.
 * The caller owns the ledger. All local descriptor storage is copied by the
 * ordinary Built-to-Checked path, never retained as fixture stack pointers. */
static XrXirStatus bound_fixture_build(const XrXirCompileContext *context, uint32_t advertised,
    uint32_t referenced, bool weak_main, XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    XrXirInstruction unit={.op=XR_XIR_RETURN};
    XrXirInstruction init[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64},
        {.op=XR_XIR_PLACE_INIT,.args={1,0}},unit};
    XrXirInstruction pure[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=3}, {.op=XR_XIR_RETURN,.args={0,0}}};
    XrXirInstruction read_slot[]={
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64},
        {.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={0,0}}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirInstruction reference[]={
        {.op=XR_XIR_FUNCTION_REF,.type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+advertised),.immediate=referenced},unit};
    XrXirInstruction slot_reference[]={
        {.op=XR_XIR_FUNCTION_REF,.type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1),.immediate=2},unit};
    XrXirInstruction indirect[]={
        {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=0}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirInstruction relay[]={
        {.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={0,1},.immediate=9}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirInstruction erased[]={
        {.op=XR_XIR_FUNCTION_REF,.type=XR_XIR_CONSTRUCTED_TYPE_BASE+(weak_main?1u:0u),.immediate=weak_main?2:3},
        {.op=XR_XIR_FUNCTION_WEAKEN,.type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2),.args={0,0}},
        {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=1}, {.op=XR_XIR_RETURN,.args={2,0}}};
    XrXirInstruction widened[]={erased[0],erased[1],erased[2],erased[3]};
    widened[1].type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+5);
    XrXirBlock two={.count=2},three={.count=3},four={.count=4};
    XrXirType parameter[]={
        XR_XIR_CONSTRUCTED_TYPE_BASE,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1),
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2),(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+3),
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+4),(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+5)};
    uint32_t operand=0;
    XrXirFunction functions[]={
        {.name="init",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&four,.block_count=1,.instructions=init,.instruction_count=4,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="main",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=pure,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="readSlot",.name_length=8,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&three,.block_count=1,.instructions=read_slot,.instruction_count=3,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="pure",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=pure,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="reference",.name_length=9,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&two,.block_count=1,.instructions=reference,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="slotReference",.name_length=13,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&two,.block_count=1,.instructions=slot_reference,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callSendable",.name_length=12,.parameters=&parameter[0],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callMain",.name_length=8,.parameters=&parameter[1],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callPlain",.name_length=9,.parameters=&parameter[2],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callPinned",.name_length=10,.parameters=&parameter[3],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="relay",.name_length=5,.parameters=&parameter[3],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=relay,.instruction_count=2,.operands=&operand,.operand_count=1,.error_type=XR_XIR_NEVER},
        {.name="erased",.name_length=6,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&four,.block_count=1,.instructions=erased,.instruction_count=4,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callSync",.name_length=8,.parameters=&parameter[4],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="callSuspends",.name_length=12,.parameters=&parameter[5],.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=indirect,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="widened",.name_length=7,.result=XR_XIR_I64,.blocks=&four,.block_count=1,.instructions=widened,.instruction_count=4,.error_type=XR_XIR_NEVER}};
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_SENDABLE|XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_MAIN},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=0},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_PINNED},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_SUSPENDS}};
    XrXirTypes types={nodes,6,NULL,NULL};
    XrXirFunctionIdentity identities[15]={{0}};
    identities[2].promises=XR_XIR_FUNCTION_MAIN;
    identities[12].promises=XR_XIR_FUNCTION_NO_SUSPEND;
    XrXirSourceModule source={"bounds",6,NULL,0,0, 0,XR_XIR_MODULE_FRESH_STORAGE};
    XrXirSlot slot={0,XR_XIR_I64,1};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,
        .slots=&slot,.slot_count=1,.entry_function=1};
    XrXirModule built={XR_XIR_BUILT,functions,15,&declarations,NULL,&types,NULL,XR_XIR_PROGRAM,NULL};
    return xir_fixture_check(context, &built, output, diagnostic);
}
static XrXirStatus bound_fixture(const XrXirCompileContext *context, uint32_t advertised,
    uint32_t referenced, XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    return bound_fixture_build(context,advertised,referenced,false,output,diagnostic);
}
/* `make` binds its parameter, a function of the type CAPTURED, into a closure
 * of the type CLOSURE. */
static XrXirStatus bound_capture(const XrXirCompileContext *context, uint32_t closure,
    uint32_t captured, XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    XrXirInstruction unit={.op=XR_XIR_RETURN};
    XrXirInstruction answer[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=3}, {.op=XR_XIR_RETURN,.args={0,0}}};
    XrXirInstruction held[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=3}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirInstruction bind[]={
        {.op=XR_XIR_FUNCTION_REF,.type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+closure),.args={0,1},.immediate=2},unit};
    XrXirBlock one={.count=1},two={.count=2};
    XrXirType parameter=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+captured);
    uint32_t operand=0;
    XrXirFunction functions[]={
        {.name="init",.name_length=4,.result=XR_XIR_UNIT,.blocks=&one,.block_count=1,.instructions=&unit,.instruction_count=1,.error_type=XR_XIR_NEVER},
        {.name="main",.name_length=4,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=answer,.instruction_count=2,.error_type=XR_XIR_NEVER},
        {.name="held",.name_length=4,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=held,.instruction_count=2,.error_type=XR_XIR_NEVER},
        {.name="make",.name_length=4,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_UNIT,.blocks=&two,.block_count=1,.instructions=bind,.instruction_count=2,.operands=&operand,.operand_count=1,.error_type=XR_XIR_NEVER}};
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_SENDABLE}};
    XrXirTypes types={nodes,2,NULL,NULL};
    XrXirSourceModule source={.name="capture",.name_length=7};
    XrXirFunctionIdentity identities[4]={{0}};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=1};
    XrXirModule built={XR_XIR_BUILT,functions,4,&declarations,NULL,&types,NULL,XR_XIR_PROGRAM,NULL};
    return xir_fixture_check(context, &built, output, diagnostic);
}
#endif // XIR_CALLABLE_BOUND_FIXTURE_H
