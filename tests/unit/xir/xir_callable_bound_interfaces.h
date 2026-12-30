/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_callable_bound_interfaces.h - What a requirement asks of the method behind it
 */
#ifndef XIR_CALLABLE_BOUND_INTERFACES_H
#define XIR_CALLABLE_BOUND_INTERFACES_H
#include "xir_construction_fixture.h"
#include "xir/xxir_implementation.h"
static XrXirStatus bound_implementation(const XrXirCompileContext *context,
    uint32_t flags,bool promised,XrXirArtifact **output,XrXirDiagnostic *diagnostic) {
    XrXirType receiver=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_NOMINAL},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=flags}};
    XrXirNominalDeclaration nominal={{"alpha",5},{"Meter",5},1,NULL,0,NULL,0,XR_XIR_NOMINAL_STRUCT,NULL,0,0,{0},.parent=0};
    XrXirNominalTable nominals={&nominal,1,NULL};
    XrXirInterfaceMethod method={{"measure",7},(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1),0,0,NULL};
    XrXirInterfaceDeclaration interface={{"alpha",5},{"Measure",7},1,NULL,0,NULL,0,&method,1};
    XrXirInterfaceTable interfaces={&interface,1};XrXirTypes types={nodes,2,&nominals,&interfaces};
    XrXirInstruction init={.op=XR_XIR_RETURN};
    XrXirInstruction answer[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=41}, {.op=XR_XIR_RETURN,.args={0,0}}};
    XrXirInstruction measure[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=41}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirBlock one={.count=1},two={.count=2};
    XrXirFunction functions[]={
        {.name="entry",.name_length=5,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=answer,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="init",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&one,.block_count=1,.instructions=&init,.instruction_count=1,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="measure",.name_length=7,.parameters=&receiver,.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=measure,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER}};
    XrXirSourceModule source={"alpha",5,NULL,0,1, 0,XR_XIR_MODULE_FRESH_STORAGE};
    XrXirFunctionIdentity identities[3]={{0}};
    identities[2].exported=1;identities[2].nominal_owner=1;identities[2].method_kind=XR_XIR_READ_METHOD;
    if(promised)identities[2].promises=XR_XIR_FUNCTION_NO_SUSPEND;
    XrXirImplementationBinding binding={{0,NULL,0},0,2};
    XrXirImplementation implementation={0,{0,NULL,0},&binding,1};XrXirImplementationTable table={&implementation,1};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=0,.implementations=&table};
    XrXirModule module={XR_XIR_BUILT,functions,3,&declarations,NULL,&types,NULL,XR_XIR_PROGRAM,NULL};
    return xir_fixture_check(context, &module, output, diagnostic);
}
static XrXirStatus bound_requirement(const XrXirCompileContext *context,uint32_t flags,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic) {
    XrXirTypeNode node={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=flags};
    XrXirInterfaceMethod method={{"measure",7},XR_XIR_CONSTRUCTED_TYPE_BASE,0,0,NULL};
    XrXirInterfaceDeclaration interface={{"alpha",5},{"Measure",7},1,NULL,0,NULL,0,&method,1};
    XrXirInterfaceTable interfaces={&interface,1};XrXirTypes types={&node,1,NULL,&interfaces};
    XrXirInstruction answer[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=41}, {.op=XR_XIR_RETURN,.args={0,0}}};
    XrXirInstruction init={.op=XR_XIR_RETURN};
    XrXirInstruction call[]={{.op=XR_XIR_CALL_REQUIREMENT,.type=XR_XIR_I64,.args={0,1}}, {.op=XR_XIR_RETURN,.args={1,0}}};
    XrXirBlock one={.count=1},two={.count=2};XrXirType parameter=XR_XIR_TYPE_PARAMETER_BASE;uint32_t operand=0;
    XrXirFunction functions[]={
        {.name="entry",.name_length=5,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=answer,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="init",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&one,.block_count=1,.instructions=&init,.instruction_count=1,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="caller",.name_length=6,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=call,.instruction_count=2,.operands=&operand,.operand_count=1,.error_type=XR_XIR_NEVER}};
    XrXirInterfaceApplication application={0,NULL,0};XrXirConstraint constraint={0,&application,1};
    XrXirGeneric generics[3]={{0}};generics[2].constraints=&constraint;generics[2].parameter_count=1;
    XrXirSourceModule source={"alpha",5,NULL,0,1, 0,XR_XIR_MODULE_FRESH_STORAGE};XrXirFunctionIdentity identities[3]={{0}};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=0};
    XrXirModule module={XR_XIR_BUILT,functions,3,&declarations,generics,&types,NULL,XR_XIR_PROGRAM,NULL};
    return xir_fixture_check(context, &module, output, diagnostic);
}
static XrXirStatus bound_invoke(const XrXirCompileContext *context,uint32_t flags,
    XrXirArtifact **output,XrXirDiagnostic *diagnostic) {
    XrXirTypeNode node={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=flags};
    XrXirTypes types={&node,1,NULL,NULL};XrXirType parameter=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirInstruction answer[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=41}, {.op=XR_XIR_RETURN,.args={0,0}}};
    XrXirInstruction init={.op=XR_XIR_RETURN};
    XrXirInstruction call[]={
        {.op=XR_XIR_INVOKE_INDIRECT,.type=XR_XIR_I64,.targets={1,2}},
        {.op=XR_XIR_INVOKE_RESULT,.type=XR_XIR_I64}, {.op=XR_XIR_RETURN,.args={2,0}},
        {.op=XR_XIR_INVOKE_ERROR,.type=XR_XIR_ERROR},
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7}, {.op=XR_XIR_RETURN,.args={5,0}}};
    XrXirBlock one={.count=1},two={.count=2},blocks[]={{.count=1},{.first=1,.count=2},{.first=3,.count=3}};
    XrXirFunction functions[]={
        {.name="entry",.name_length=5,.parameters=NULL,.parameter_count=0,.result=XR_XIR_I64,.blocks=&two,.block_count=1,.instructions=answer,.instruction_count=2,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="init",.name_length=4,.parameters=NULL,.parameter_count=0,.result=XR_XIR_UNIT,.blocks=&one,.block_count=1,.instructions=&init,.instruction_count=1,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER},
        {.name="caller",.name_length=6,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_I64,.blocks=blocks,.block_count=3,.instructions=call,.instruction_count=6,.operands=NULL,.operand_count=0,.error_type=XR_XIR_NEVER}};
    XrXirSourceModule source={"alpha",5,NULL,0,1, 0,XR_XIR_MODULE_FRESH_STORAGE};XrXirFunctionIdentity identities[3]={{0}};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=0};
    XrXirModule module={XR_XIR_BUILT,functions,3,&declarations,NULL,&types,NULL,XR_XIR_PROGRAM,NULL};
    return xir_fixture_check(context, &module, output, diagnostic);
}
/* The method keeps the promise of its requirement not to wait. Without a
 * known method the call waits unless the requirement says that it does not. */
static void bound_interfaces(void) {
    static const uint32_t flags[]={0,1,2,3,4,5,8,9};
    XrXirCompileContext context=bound_owner(bound_caps());XrXirDiagnostic diagnostic={0};
    for(uint32_t n=0;n<8;++n) {
        const bool waits=!(flags[n]&XR_XIR_CALLABLE_NO_SUSPEND);
        for(uint32_t promised=0;promised<2;++promised) {
            XrXirArtifact *checked=NULL;const bool allowed=waits || promised;
            XrXirStatus status=bound_implementation(&context,flags[n],promised!=0,&checked,&diagnostic);
            if(status!=(allowed?XR_XIR_OK:XR_XIR_BAD_TYPE))fprintf(stderr,"impl flags%u promised%u status%u f%u i%u\n",flags[n],promised,status,diagnostic.function,diagnostic.instruction);
            CHECK(status==(allowed?XR_XIR_OK:XR_XIR_BAD_TYPE) && (checked!=NULL)==allowed);
            xr_xir_compile_artifact_free(checked);
        }
        for(uint32_t invoke=0;invoke<2;++invoke) {
            XrXirArtifact *checked=NULL;XrXirEffects *effects=NULL;
            XrXirStatus status=invoke?bound_invoke(&context,flags[n],&checked,&diagnostic):bound_requirement(&context,flags[n],&checked,&diagnostic);
            if(status!=XR_XIR_OK)fprintf(stderr,"abstract flags%u invoke%u status%u f%u i%u\n",flags[n],invoke,status,diagnostic.function,diagnostic.instruction);
            CHECK(status==XR_XIR_OK && checked && xr_xir_compile_effects_analyze(checked,&effects)==XR_XIR_OK && effects);
            XrXirEffectFacts read=xr_xir_effects_read(effects,2);
            CHECK(read.status==XR_XIR_OK && read.control.suspend==(waits?XR_XIR_EFFECT_UNKNOWN:XR_XIR_EFFECT_NONE));
            xr_xir_compile_effects_free(effects);xr_xir_compile_artifact_free(checked);
        }
    }
    bound_owner_free(&context);
}
#endif // XIR_CALLABLE_BOUND_INTERFACES_H
