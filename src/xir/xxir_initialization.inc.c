/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_initialization.inc.c - Shared initialization flow for executable and detached regions
 *
 * KEY CONCEPT:
 *   Detached entries inherit a checkpoint without adding executable control flow.
 */
typedef struct InitializationNode {
    const XrXirFunction *function;
    const XrXirInitializationRegion *region; /* Or NULL in the executable function. */
    const XrXirInstruction *op;
    uint32_t head, instruction, block;
    uint8_t state;
} InitializationNode;
typedef struct InitializationEdge { uint32_t source, next; bool transfer; } InitializationEdge;
typedef struct InitializationView {
    const XrXirFunction *function;
    const XrXirInitializationRegion *region;
    uint32_t first, offset;
} InitializationView;
typedef struct InitializationGraph {
    InitializationView *views;
    InitializationNode *nodes;
    InitializationEdge *edges;
    uint32_t view_count, node_count, edge_count;
    /* One byte for each instruction where a cancelled wait can end, or NULL
     * while calls that can wait are not told apart from calls that cannot. */
    const uint8_t *waits;
} InitializationGraph;

static void initialization_free(InitializationGraph *graph) {
    xr_compile_resources_free(graph->views); xr_compile_resources_free(graph->nodes); xr_compile_resources_free(graph->edges);
}
static void initialization_edge(InitializationGraph *graph, uint32_t source, uint32_t target, bool transfer) {
    uint32_t index = graph->edge_count++;
    graph->edges[index] = (InitializationEdge){source,graph->nodes[target].head,transfer};
    graph->nodes[target].head = index;
}
static XrXirStatus initialization_allocate(InitializationGraph *graph, const XrXirFunction *function,
    const XrXirInitializationRegion *regions, XrXirCompileContext *remaining) {
    XrXirStatus allocation_status = XR_XIR_OK;
    uint64_t views = 1, nodes = (uint64_t)function->instruction_count+1;
    for (const XrXirInitializationRegion *r=regions; r; r=r->next) {

        if (r->first_instruction > r->function.instruction_count || r->first_block > r->function.block_count)
            return XR_XIR_BAD_STRUCTURE;
        ++views; nodes += (uint64_t)r->function.instruction_count-r->first_instruction+1;
        if (views>UINT32_MAX || nodes>UINT32_MAX) return XR_XIR_BUDGET;
    }
    uint64_t edges = nodes*3+views;
    uint64_t bytes = views*sizeof(*graph->views)+nodes*sizeof(*graph->nodes)+edges*sizeof(*graph->edges);
    if (views>UINT32_MAX || nodes>UINT32_MAX || edges>UINT32_MAX || bytes>SIZE_MAX ||
        !(bytes <= SIZE_MAX)) return XR_XIR_BUDGET;
    graph->views=xir_compile_calloc(remaining, (size_t)views,sizeof(*graph->views), &allocation_status);
    graph->nodes=xir_compile_calloc(remaining, (size_t)nodes,sizeof(*graph->nodes), &allocation_status);
    graph->edges=xir_compile_calloc(remaining, (size_t)edges,sizeof(*graph->edges), &allocation_status);
    if (!graph->views || !graph->nodes || !graph->edges) return allocation_status;
    graph->view_count=(uint32_t)views; graph->node_count=(uint32_t)nodes;
    graph->views[0]=(InitializationView){function,NULL,0,0};
    uint32_t index=1, offset=function->instruction_count+1;
    for (const XrXirInitializationRegion *r=regions; r; r=r->next) {
        graph->views[index++]=(InitializationView){&r->function,r,r->first_instruction,offset};
        offset+=r->function.instruction_count-r->first_instruction+1;
    }
    for (uint32_t n=0;n<graph->node_count;++n) graph->nodes[n].head=UINT32_MAX;
    return XR_XIR_OK;
}
typedef struct InitializationConnect {
    InitializationGraph *graph;
    const InitializationView *view;
} InitializationConnect;
static XrXirStatus initialization_successor(void *opaque, const XirInstructionFlowEdge *edge) {
    InitializationConnect *connect = opaque;
    const InitializationView *view = connect->view;
    if (edge->kind != XIR_INSTRUCTION_FLOW_NEXT && view->region &&
        edge->target_block < view->region->first_block) return XR_XIR_OK;
    if (edge->target < view->first || edge->target > view->function->instruction_count ||
        (edge->kind == XIR_INSTRUCTION_FLOW_TARGET && !view->region &&
         edge->target == view->function->instruction_count)) return XR_XIR_BAD_STRUCTURE;
    initialization_edge(connect->graph, view->offset + edge->source - view->first,
        view->offset + edge->target - view->first, true);
    return XR_XIR_OK;
}
static XrXirStatus initialization_connect(InitializationGraph *graph) {
    for (uint32_t v=0;v<graph->view_count;++v) {
        const InitializationView *view=&graph->views[v];
        const XrXirFunction *function=view->function;
        uint32_t owner=view->region ? view->region->first_block : 0;
        for (uint32_t i=view->first;i<function->instruction_count;++i) {

            const XrXirInstruction *op=&function->instructions[i];
            uint32_t node=view->offset+i-view->first;
            while (owner+1<function->block_count && function->blocks[owner+1].first<=i) ++owner;
            graph->nodes[node].block=owner;
            graph->nodes[node].function=function; graph->nodes[node].region=view->region; graph->nodes[node].op=op; graph->nodes[node].instruction=i;
            InitializationConnect connect = {graph, view};
            XrXirStatus status = xr_xir_instruction_flow_visit(function, i, owner,
                XIR_INSTRUCTION_FLOW_ALL, initialization_successor, &connect);
            if (status != XR_XIR_OK) return status;
            /* A wait that ends early has not made its result. */
            if (graph->waits && graph->waits[i] && function->blocks[owner].unwind)
                initialization_edge(graph, node, function->blocks[function->blocks[owner].unwind-1].first, false);
        }
        if (!view->region) continue;
        const InitializationView *parent=NULL;
        for (uint32_t p=0;p<graph->view_count;++p) {

            if (graph->views[p].region==view->region->parent) { parent=&graph->views[p]; break; }
        }
        uint32_t checkpoint=view->region->checkpoint;
        if (!parent || checkpoint<parent->first || checkpoint>parent->function->instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        initialization_edge(graph,parent->offset+checkpoint-parent->first,view->offset,false);
    }
    return XR_XIR_OK;
}
/* Whether an operand of this node names one place of the executable function. */
static bool initialization_names(const InitializationNode *node, uint32_t id, uint32_t place) {
    if (!node->region) return id==place;
    return id<node->function->parameter_count+node->function->instruction_count && node->region->values[id]==place;
}
/* A write to the whole place starts it. */
/* A reference to a whole place counts where it is used, not where it is made. */
static bool initialization_borrows(const InitializationNode *node) {
    return node->op->op==XR_XIR_PLACE_BORROW &&
        xr_xir_place_kind(node->function,node->op->args[0])==XR_XIR_PLACE_LOCAL;
}
static bool initialization_writes(XrXirOp op) {
    return op==XR_XIR_PLACE_WRITE;
}
static XrXirStatus initialization_solve(InitializationGraph *graph, uint32_t declaration,
    uint32_t place) {
    for (uint32_t n=0;n<graph->node_count;++n) graph->nodes[n].state=1;
    bool changed=true;
    while (changed) {
        changed=false;
        for (uint32_t n=0;n<graph->node_count;++n) {

            uint8_t state=n ? 1 : 0;
            for (uint32_t e=graph->nodes[n].head;e!=UINT32_MAX;e=graph->edges[e].next) {

                const InitializationEdge *edge=&graph->edges[e];
                const InitializationNode *source=&graph->nodes[edge->source];
                uint8_t incoming=source->state;
                if (edge->transfer && source->op) {
                    if (!source->region && source->instruction==declaration) incoming=0;
                    if (initialization_writes(source->op->op) && initialization_names(source,source->op->args[0],place)) incoming=3;
                    if (source->op->op==XR_XIR_RELEASE && initialization_names(source,source->op->args[0],place)) incoming&=2;
                }
                state=(uint8_t)((state&incoming&1)|((state|incoming)&2));
            }
            if (graph->nodes[n].state!=state) {graph->nodes[n].state=state;changed=true;}
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus initialization_reads(const InitializationGraph *graph, uint32_t place,
    bool readonly, VerifyContext *context) {
    for (uint32_t n=0;n<graph->node_count;++n) {

        const InitializationNode *node=&graph->nodes[n];
        const XrXirInstruction *op=node->op;
        if (!op) continue;
        context->location.instruction=node->instruction; context->location.block=node->block;
        if (initialization_writes(op->op) && initialization_names(node,op->args[0],place)) {
            if (readonly && (node->state&2)) {
                context->location.reason=XR_XIR_DIAGNOSTIC_READONLY_WRITE;
                return XR_XIR_BAD_VALUE;
            }
            continue;
        }
        if (op->op==XR_XIR_PHI || (op->op==XR_XIR_RELEASE && op->immediate) || initialization_borrows(node)) continue;
        uint32_t count=operand_count(node->function,op,context->module);

        for (uint32_t a=0;a<count;++a) {
            uint32_t id=xr_xir_op_uses_operand_table(op->op) ? node->function->operands[op->args[0]+a] : op->args[a];
            if (!a && (op->op==XR_XIR_FIELD_PLACE || op->op==XR_XIR_INDEX_PLACE)) continue;
            for (;;) {
                XrXirPlaceKind kind=xr_xir_place_kind(node->function,id);
                if (kind!=XR_XIR_PLACE_FIELD && kind!=XR_XIR_PLACE_INDEX) break;

                id=node->function->instructions[id-node->function->parameter_count].args[0];
            }
            id=xr_xir_borrowed_binding(node->function,id);
            if (!initialization_names(node,id,place)) continue;
            if (!(node->state&1)) {
                context->location.reason=XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ;
                return XR_XIR_BAD_VALUE;
            }
            if (readonly && xr_xir_operand_role(op->op,a)==XR_XIR_OPERAND_WRITE) {
                context->location.reason=XR_XIR_DIAGNOSTIC_READONLY_WRITE;
                return XR_XIR_BAD_VALUE;
            }
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus initialization_check(const XrXirFunction *function,
    const XrXirInitializationRegion *regions, const uint8_t *waits, VerifyContext *context) {
    InitializationGraph graph={.waits=waits}; XrXirStatus status=XR_XIR_OK;
    for (uint32_t i=0;i<function->instruction_count && status==XR_XIR_OK;++i) {

        if (function->instructions[i].op!=XR_XIR_LOCAL_UNINIT) continue;
        if (!graph.nodes) {
            status=initialization_allocate(&graph,function,regions,&context->remaining);
            if (status==XR_XIR_OK) status=initialization_connect(&graph);
        }
        uint32_t place=function->parameter_count+i;
        if (status==XR_XIR_OK) status=initialization_solve(&graph,i,place);
        if (status==XR_XIR_OK) status=initialization_reads(&graph,place,function->instructions[i].immediate!=0,context);
    }
    initialization_free(&graph); return status;
}
XrXirStatus xr_xir_compile_initialization_check(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, const XrXirInitializationRegion *regions, XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    if (diagnostic) *diagnostic=(XrXirDiagnostic){XR_XIR_BAD_STRUCTURE,function,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    if (!module || !module->functions || function>=module->function_count || !remaining) return XR_XIR_BAD_STRUCTURE;
    VerifyContext context={*remaining,{XR_XIR_OK,function,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0},module,{remaining->resources,NULL},{remaining->resources,NULL,0},NULL,0,false,NULL,NULL,{0},{0},{0},NULL};
    XrXirStatus status=initialization_check(&module->functions[function],regions,NULL,&context);
    *remaining=context.remaining;
    context.location.status=status;
    if (diagnostic) *diagnostic=context.location;
    xir_type_scratch_free(&context.pending);
    xr_xir_constraint_scratch_free(&context.scratch);
    xir_compile_class_method_index_free(&context.class_methods);
    return status;
}
