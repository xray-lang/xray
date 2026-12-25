/* Copyright (c) 2026 Xinglei Xu. MIT License. */
/* Both cleanups of these functions end by printing the value they captured. A
 * copy that an error or a cancellation passes through is then marked as left. */
static bool cleanup_leaves(const XrXirFunction *function,uint32_t jump) {
    if (function->instructions[jump].op!=XR_XIR_JUMP) return false;
    uint32_t last=jump;
    /* What the scope held ends between the cleanup and the jump. */
    while (last && function->instructions[last-1].op==XR_XIR_RELEASE) --last;
    if (last && function->instructions[last-1].op==XR_XIR_CLEANUP_EXIT) --last;
    return last && function->instructions[last-1].op==XR_XIR_PRINT;
}
static bool cleanup_precedes(const XrXirFunction *function,uint32_t block) {
    uint32_t entries=0,cleanups=0;
    for (uint32_t i=0;i<function->instruction_count;++i) {
        const XrXirInstruction *op=&function->instructions[i];
        if (op->targets[0]!=block || op->op!=XR_XIR_JUMP) continue;
        ++entries;cleanups+=cleanup_leaves(function,i);
    }
    return entries && entries==cleanups;
}
/* Every way out of a function runs behind the cleanups of its scopes. */
static void cleanup_exits(const XrXirArtifact *artifact) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    const char *names[]={"cleanupNested","cleanupError"};
    for (unsigned n=0;n<2;++n) {
        const XrXirFunction *function=&module->functions[root_find(module,names[n])];
        uint32_t returns=0,throws=0;
        for (uint32_t b=0;b<function->block_count;++b) {
            const XrXirBlock *block=&function->blocks[b];
            XrXirOp end=function->instructions[block->first+block->count-1].op;
            if (end!=XR_XIR_RETURN && end!=XR_XIR_THROW) continue;
            CHECK(cleanup_precedes(function,b));
            if (end==XR_XIR_RETURN) ++returns;
            else ++throws;
        }
        CHECK(returns && (throws!=0)==(n==1));
    }
}
/* The trees of two sibling scopes share one end. */
static void cleanup_sibling_trees(const XrXirArtifact *artifact) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    const XrXirFunction *function=&module->functions[root_find(module,"cleanupSiblings")];
    uint32_t ends=0,leaves=0;
    for (uint32_t i=0;i<function->instruction_count;++i) {
        const XrXirInstruction *op=&function->instructions[i];
        ends+=op->op==XR_XIR_UNWIND;
        leaves+=op->op==XR_XIR_JUMP && function->instructions[function->blocks[op->targets[0]].first].op==XR_XIR_UNWIND;
    }
    CHECK(ends==1 && leaves==2);
}
/* The join at the end of a scope is a wait. A cancelled wait joins the scope
 * once more, and so does every scope around it. */
static void cleanup_scope_joins(const XrXirArtifact *artifact) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    const XrXirFunction *function=&module->functions[root_find(module,"cleanupMembers")];
    uint32_t begins=0,joins[3]={0},covered=0;
    for (uint32_t b=0;b<function->block_count;++b) {
        const XrXirBlock *block=&function->blocks[b];
        bool waits=false;
        for (uint32_t i=block->first;i<block->first+block->count;++i) {
            const XrXirInstruction *op=&function->instructions[i];
            waits|=op->op==XR_XIR_TASK_YIELD || (op->op==XR_XIR_SCOPE_JOIN && !op->immediate);
            begins+=op->op==XR_XIR_SCOPE_BEGIN;
            if (op->op==XR_XIR_SCOPE_JOIN) ++joins[op->immediate];
        }
        CHECK(waits==(block->unwind!=0));
        if (!block->unwind) continue;
        const XrXirInstruction *join=&function->instructions[function->blocks[block->unwind-1].first];
        CHECK(join->op==XR_XIR_SCOPE_JOIN && join->immediate==2);
        ++covered;
    }
    CHECK(begins==3 && joins[0]==3 && joins[2]==3 && covered==4);
}
static void cleanup_flow_expectations(const XrXirArtifact *artifact) {
    cleanup_exits(artifact);
    cleanup_sibling_trees(artifact);
    cleanup_scope_joins(artifact);
}
static void cleanup_flow_cases(void) {
    EffectMark baseline=effect_mark();
    XrXirArtifact *source=root_source("cleanup_flow.xr",XR_XIR_OK),*cold=NULL;
    cleanup_flow_expectations(source);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(source,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(source);
    CHECK(xr_xir_compile_checked_read(&effect_context,packet.bytes,packet.length,&cold,NULL)==XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    cleanup_flow_expectations(cold);
    xr_xir_compile_artifact_free(cold);
    effect_mark_check(baseline);
    puts("Cleanups in front of every exit, one end of the cancelled trees and joins of task scopes PASS");
}
