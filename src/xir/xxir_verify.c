/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_verify.c - Bounded stage, type, CFG, and SSA validation
 *
 * KEY CONCEPT:
 *   Structural admission precedes graph traversal. Dominance is checked from
 *   control flow, never inferred from the order of blocks in storage.
 *   A protected block may fault before any of its instructions completes, so
 *   its panic edge leaves from the block's start: a handler sees only values
 *   that strictly dominate every block it protects.
 */

#include "../hir/xhir_escape.h"
#include "xxir_internal.h"
#include "xxir_result_access_internal.h"
#include "xxir_intrinsic.h"
#include "xxir_source_replay_internal.h"
#include "xxir_map.h"
#include "xxir_task_shapes.h"
#include "xxir_compile_memory.h"
#include "xxir_defaults_internal.h"
#include "xxir_generic.h"
#include "xxir_types.h"
#include "xxir_data_union.h"
#include "xxir_json_domain.h"
#include "xxir_class_hierarchy_internal.h"
#include "xxir_task_local_type.h"
#include "xxir_class_method_internal.h"
#include "xxir_class_stage_internal.h"
#include "xxir_pointer.h"
#include "xxir_task_result.h"
#include "xxir_native_callable.h"
#include "xxir_display.h"
#include "xxir_view_types_internal.h"
#include "xxir_view_access_internal.h"
#include "xxir_view_prepare_internal.h"
#include "xxir_task_shapes.h"
#include "xxir_operand_roles.h"
#include "xxir_initialization.h"
#include "xxir_slot_access_internal.h"
#include "xxir_constraint_proof.h"
#include "xxir_constraint_proof_internal.h"
#include "xxir_hashable_internal.h"
#include "xxir_type_scratch_internal.h"
#include "xxir_implementation_verify.h"
#include "../base/xmalloc.h"
#include <limits.h>

typedef enum ResultRule {
    RULE_UNIT, RULE_BOOL, RULE_I64, RULE_INTEGER, RULE_NUMBER, RULE_FLOAT, RULE_SCALAR, RULE_VALUE, RULE_OWNED, RULE_STRING, RULE_RUNE, RULE_CALL, RULE_ATOMIC, RULE_ARRAY, RULE_NOMINAL, RULE_ROOT, RULE_PANIC, RULE_ERROR_BOUND
} ResultRule;
typedef struct OpRule {
    uint8_t stages;
    ResultRule result;
    uint8_t operands;
    uint8_t edges;
    bool terminal;
} OpRule;

static const OpRule op_rules[XR_XIR_OP_COUNT] = {
    {0, RULE_UNIT, 0, 0, false},
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) \
    {stages, RULE_##rule, operands, edges, terminal != 0},
#include "xxir_ops.def"
#undef XR_XIR_OP
};

typedef struct VerifyContext {
    XrXirCompileContext remaining;
    XrXirDiagnostic location;
    const XrXirModule *module;
    XirConstraintScratch scratch;
    XirTypeScratch pending;
    /* Function graph views borrow this freshly rebuilt verifier-local storage. */
    void *graph_storage;
    size_t graph_capacity;
    bool literal_type_names;
    /* The caller retains complete facts for this verification only. */
    const XrXirConstruction *construction;
    XrCompileRequestControl *control; /* Borrowed by this synchronous verification. */
    XirEffectIndirectBindings indirect_bindings;
    XirResultAccess result_access;
} VerifyContext;

typedef struct Graph {
    void *storage;
    uint32_t *owner;
    uint32_t *queue;
    uint32_t *head;
    uint32_t *fault_head;
    uint32_t *predecessor;
    uint32_t *next;
    uint8_t *reachable;
    uint64_t *dominators;
    uint64_t *meet;
    uint32_t words;
} Graph;

static bool spend_count(uint32_t *remaining, uint32_t amount) {
    if (amount > *remaining)
        return false;
    *remaining -= amount;
    return true;
}

static bool scalar(XrXirType type) {
    return type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
}

static uint32_t operand_count_metadata(const XrXirTypes *types,const XrXirDeclarations *declarations,
    XrXirType result,XrXirType cell,bool generator,const XrXirInstruction *op) {
    if (xr_xir_op_uses_owner_slots(op->op)) return 0;
    if (op->op==XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(types,op->type)) return 0;
    if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_STORE)
        return declarations ? xr_xir_slot_payload_operands(declarations->slots,
            declarations->slot_count,op) : 1u;
    if (op->op == XR_XIR_CELL_NEW || op->op == XR_XIR_CELL_READ || op->op==XR_XIR_CELL_NEW_TAKE || op->op==XR_XIR_CELL_TAKE ||
        op->op == XR_XIR_CELL_WRITE || op->op==XR_XIR_CELL_WRITE_TAKE || op->op == XR_XIR_CELL_LOCAL_WRITE)
        return xr_xir_cell_payload_operands(types,op->op == XR_XIR_CELL_NEW || op->op==XR_XIR_CELL_NEW_TAKE ? op->type : cell,op->op);
    if (xr_xir_op_uses_operand_table(op->op)) return op->args[1];
    if (op->op==XR_XIR_GENERATOR_YIELD) return xr_xir_iterator_element(types,result)!=XR_XIR_UNIT;
    return op->op == XR_XIR_RETURN ? (!generator && result != XR_XIR_UNIT) : op_rules[op->op].operands;
}
static uint32_t operand_count(const XrXirFunction *function,const XrXirInstruction *op,
    const XrXirModule *module) {
    XrXirType cell=XR_XIR_UNIT;
    if (op->op == XR_XIR_CELL_READ || op->op==XR_XIR_CELL_TAKE || op->op==XR_XIR_CELL_WRITE_TAKE || op->op == XR_XIR_CELL_WRITE || op->op == XR_XIR_CELL_LOCAL_WRITE)
        cell=xr_xir_operand_type(function,op->args[0]);
    return operand_count_metadata(module->types,module->declarations,function->result,cell,
        xr_xir_function_is_generator(module,(uint32_t)(function-module->functions)),op);
}

XR_FUNC uint32_t xir_instruction_operand_count(const XrXirFunction *function,
    const XrXirInstruction *op, const XrXirModule *module) {
    return operand_count(function,op,module);
}

#include "xxir_cell_provenance.inc.c"

static XrXirStatus declaration_instruction(const XrXirFunction *function,
                                           const XrXirInstruction *op, const XrXirModule *module,
                                           const XrXirConstruction *construction) {
    const XrXirDeclarations *d = module->declarations;
    if (op->op==XR_XIR_GENERATOR_YIELD &&
        !xr_xir_function_is_generator(module,(uint32_t)(function-module->functions))) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_CONST_STRING)
        return d && op->immediate >= 0 && (uint64_t) op->immediate < d->literal_count ?
            XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    if(op->op==XR_XIR_MAP_LITERAL) {
        if(!d || op->immediate<0 || (uint64_t)op->immediate>=d->map_literal_count)return XR_XIR_BAD_STRUCTURE;
        uint32_t caller=(uint32_t)(function-module->functions);
        return d->functions[caller].module==d->map_literals[op->immediate].module?XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
    }
    if (op->op != XR_XIR_SLOT_LOAD && op->op != XR_XIR_SLOT_INIT && op->op != XR_XIR_SLOT_STORE &&
        op->op != XR_XIR_SLOT_PLACE)
        return XR_XIR_OK;
    if (!d || op->immediate < 0 || (uint64_t) op->immediate >= d->slot_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSlot *slot = &d->slots[op->immediate];
    uint32_t caller = (uint32_t) (function - module->functions);
    uint32_t from=d->functions[caller].module;
    if (from!=slot->module && (op->op!=XR_XIR_SLOT_LOAD ||
        !xir_slot_public_read(d,xr_xir_compile_construction_slots(construction),from,(uint32_t)op->immediate)))
        return XR_XIR_BAD_STRUCTURE;
    if ((op->op == XR_XIR_SLOT_LOAD || op->op == XR_XIR_SLOT_PLACE) && op->type != slot->type) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_SLOT_INIT && d->modules[slot->module].initializer != caller)
        return XR_XIR_BAD_STRUCTURE;
    if (op->op == XR_XIR_SLOT_STORE ||
        (op->op == XR_XIR_SLOT_PLACE && slot->mutable)) return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}

#include "xxir_requirement_verify.inc.c"
#include "xxir_slot_group_verify.inc.c"
#include "xxir_task_verify.inc.c"
#include "xxir_task_scope_verify.inc.c"

static XrXirStatus instruction_direct_call_shape(const XrXirFunction *function,
    const XrXirInstruction *op,VerifyContext *context) {
    const XrXirModule *module=context->module;
    XrXirCompileContext *remaining=&context->remaining;
    const XrXirConstruction *construction=context->construction;
    uint32_t caller_id=(uint32_t)(function-module->functions);
    if (op->immediate < 0 || (uint64_t) op->immediate >= module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    if (module->declarations && (module->declarations->functions[op->immediate].promises &
        XR_XIR_FUNCTION_PACKAGE_C) && op->op != XR_XIR_CALL) return XR_XIR_BAD_TYPE;
    if (module->declarations && (xir_sys_direct_native_id(
        module->declarations->functions[op->immediate].native_callable)||xir_path_native_id(
        module->declarations->functions[op->immediate].native_callable)||xir_os_exec_native_id(
        module->declarations->functions[op->immediate].native_callable)) && op->op!=XR_XIR_CALL) return XR_XIR_BAD_TYPE;
    if(module->declarations&&xir_os_exec_native_id(module->declarations->functions[op->immediate].native_callable)&&
        !xir_os_native_scope(module->declarations,caller_id,module->function_count))return XR_XIR_BAD_TYPE;
    if (xr_xir_function_is_generator(module,(uint32_t)op->immediate)!=
        (op->op==XR_XIR_GENERATOR_NEW)) return XR_XIR_BAD_TYPE;
    bool scoped_authorized=false;
    if (module->declarations && module->declarations->functions[op->immediate].native_callable==
        XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN) {
        if (op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE) return XR_XIR_BAD_TYPE;
        XirEffectInput input={module,construction,context->control};
        XrXirStatus status=xir_compile_buffer_scoped_site(remaining,input,caller_id,
            (uint32_t)(op-function->instructions),&scoped_authorized);
        if (status!=XR_XIR_OK) return status;
        if (!scoped_authorized) return XR_XIR_BAD_TYPE;
    }
    bool class_stage_authorized=false;
    if(module->declarations && module->declarations->functions[op->immediate].method_kind==XR_XIR_CONSTRUCTOR_FIELDS) {
        XrXirStatus status=xir_compile_class_stage_call(module,caller_id,(uint32_t)(op-function->instructions),context->control);
        if(status!=XR_XIR_OK)return status;
        class_stage_authorized=true;
    }
    bool bound_helper=false,default_authorized=false;
    XrXirStatus helper_status=xr_xir_compile_default_helper(remaining, module, (uint32_t)op->immediate, &bound_helper);
    if (helper_status!=XR_XIR_OK) return helper_status;
    helper_status=xir_compile_default_call_origin(remaining,module,caller_id,
        (uint32_t)(op-function->instructions),(uint32_t)op->immediate,&default_authorized);
    if(helper_status!=XR_XIR_OK) return helper_status;
    if (bound_helper && ((op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE) ||
        !default_authorized))
        return XR_XIR_BAD_STRUCTURE;
    bool registration = op->op == XR_XIR_CLEANUP_REGISTER;
    if ((registration && !module->declarations) || (module->declarations &&
        module->declarations->functions[op->immediate].cleanup_owner != (registration ? caller_id + 1 : 0)))
        return XR_XIR_BAD_STRUCTURE;
    if (module->declarations && module->declarations->functions[op->immediate].capture_owner) {
        uint32_t owner=module->declarations->functions[op->immediate].capture_owner-1, current=caller_id;
        while (current!=owner) {
            if (current>=module->function_count || !module->declarations->functions[current].capture_owner)
                return XR_XIR_BAD_STRUCTURE;
            current=module->declarations->functions[current].capture_owner-1;
        }
    }
    const XrXirFunction *callee = &module->functions[op->immediate];
    uint32_t arguments=0,count=0;
    if(!xr_xir_direct_argument_range(op,&arguments,&count))return XR_XIR_BAD_STRUCTURE;
    if ((op->op != XR_XIR_FUNCTION_REF && callee->parameter_count != count) || (callee->parameter_count && !callee->parameters))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus generic_status = xir_compile_generic_call_with_reader(remaining, module, construction, caller_id, op, context->control);
    if (generic_status != XR_XIR_OK) return generic_status;
    if (registration && module->generics) {
        const XrXirGeneric *owner = &module->generics[caller_id];
        if (op->type_arguments[1] != owner->parameter_count) return XR_XIR_BAD_TYPE;
        for (uint32_t a = 0; a < owner->parameter_count; ++a) {

            if (owner->arguments[op->type_arguments[0] + a] != (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + a))
                return XR_XIR_BAD_TYPE;
        }
    }
    XrXirType result = op->type;
    if (xr_xir_op_is_spawn(op->op)) {
        generic_status = task_go_shape(module, op);
        if (generic_status != XR_XIR_OK) return generic_status;
        result = xr_xir_task_element(module->types, op->type);
        const XrXirTypeNode *task=xr_xir_type_node(module->types,op->type);
        /* A thread is an unscoped pinned spawn that is never cancelled. */
        if (xr_xir_type_is_thread(module->types,op->type) && op->op!=XR_XIR_GO_PINNED) return XR_XIR_BAD_TYPE;
        generic_status=xr_xir_compile_call_type_matches(remaining,module,caller_id,op,callee->error_type,task->result);
        if (generic_status!=XR_XIR_OK) return generic_status;
    }
    const XrXirTypeNode *signature = NULL;
    if (op->op == XR_XIR_FUNCTION_REF) {
        signature = xr_xir_callable_signature(module->types, op->type);
        if (!module->declarations || !signature || op->args[1] > callee->parameter_count ||
            op->args[1] < module->declarations->functions[op->immediate].capture_count ||
            signature->parameter_count != callee->parameter_count - op->args[1])
            return XR_XIR_BAD_TYPE;
        if ((signature->flags & XR_XIR_CALLABLE_NO_SUSPEND) &&
            !(module->declarations->functions[op->immediate].promises & XR_XIR_FUNCTION_NO_SUSPEND))
            return XR_XIR_BAD_TYPE;
        if ((signature->flags & XR_XIR_CALLABLE_C_ABI) &&
            (op->args[1] || callee->error_type != XR_XIR_NEVER ||
             module->declarations->functions[op->immediate].native_callable ||
             module->declarations->functions[op->immediate].method_kind != XR_XIR_NON_MEMBER))
            return XR_XIR_BAD_TYPE;
        if (!!(signature->flags & XR_XIR_CALLABLE_REST) !=
            !!(module->declarations->functions[op->immediate].promises & XR_XIR_FUNCTION_REST) ||
            ((signature->flags & XR_XIR_CALLABLE_REST) && op->args[1] >= callee->parameter_count))
            return XR_XIR_BAD_TYPE;
        result = signature->result;
        generic_status = xr_xir_compile_call_type_matches(remaining,module,caller_id,op,callee->error_type,signature->element);
        if (generic_status != XR_XIR_OK) return generic_status;
    }
    generic_status = xr_xir_compile_call_type_matches(remaining, module, caller_id, op, callee->result, result);
    if (generic_status != XR_XIR_OK) return generic_status;
    if (signature) for (uint32_t p = 0; p < signature->parameter_count; ++p) {
        if (!xr_xir_callable_parameter_storage_valid(module->types, &signature->parameters[p])) return XR_XIR_BAD_TYPE;
        bool escaping=xr_xir_function_parameter_escaping(callee,p+op->args[1]) ||
            (!xr_xir_callable_signature(module->types,callee->parameters[p+op->args[1]]) &&
             xr_xir_callable_signature(module->types,signature->parameters[p].type) &&
             !xr_xir_type_is_c_callable(module->types,signature->parameters[p].type));
        if(signature->parameters[p].escaping!=(uint32_t)escaping ||
            signature->parameters[p].mode!=xr_xir_declared_parameter_mode(module->types,
            callee->parameters[p+op->args[1]],callee->consume_parameters,callee->consume_parameter_count,p+op->args[1]))
            return XR_XIR_BAD_TYPE;
        generic_status = xr_xir_compile_call_type_matches(remaining, module, caller_id, op, callee->parameters[p + op->args[1]], signature->parameters[p].type);
        if (generic_status != XR_XIR_OK) return generic_status;
    }
    if (module->declarations && !requirement_origin(module,caller_id,(uint32_t)(op - function->instructions)) &&
        !default_authorized) {
        const XrXirDeclarations *d = module->declarations;
        /* The same complete construction pass has already bound every
         * private literal-helper use to this exact CALL coordinate. It
         * does not replace ordinary imports, type or member checks. */
        bool materializer=d->functions[op->immediate].method_kind==XR_XIR_MATERIALIZER;
        if (materializer && op->op!=XR_XIR_CALL) return XR_XIR_BAD_TYPE;
        uint32_t caller_module = d->functions[caller_id].module;
        uint32_t callee_module = d->functions[op->immediate].module;
        if ((d->functions[op->immediate].member_access && !class_stage_authorized &&
                d->functions[caller_id].nominal_owner != d->functions[op->immediate].nominal_owner) ||
            (uint32_t) op->immediate == d->modules[callee_module].initializer)
            return XR_XIR_BAD_STRUCTURE;
        bool imported = xr_xir_imports_callee(d,caller_module,&d->functions[op->immediate]);
        bool private_call = !xr_xir_module_same_scope(d,caller_module,callee_module) &&
            !d->functions[op->immediate].exported && !materializer;
        if (!imported || private_call) {
            bool json_record;
            XrXirStatus status = xir_json_record_call_authorized(module, caller_id,
                (uint32_t)(op - function->instructions), (uint32_t)op->immediate, &json_record);
            if (status != XR_XIR_OK) return status;
            if (json_record) return XR_XIR_OK;
            if (!imported) return XR_XIR_BAD_STRUCTURE;
        }
        if (private_call) {
            bool source_visible = scoped_authorized || class_stage_authorized;
            if (!source_visible) {
                XrXirStatus status = instance_call_visibility(module, caller_id,
                    (uint32_t)(op - function->instructions), (uint32_t)op->immediate, &source_visible);
                if (status != XR_XIR_OK) return status;
            }
            if (!source_visible) return XR_XIR_BAD_STRUCTURE;
        }
    }

    return XR_XIR_OK;
}

/* A Context owns the chain its field holds, so only the canonical prelude
 * captures a chain or makes a Context. */
static bool function_in_prelude(const XrXirModule *module,uint32_t function) {
    const XrXirDeclarations *d=module->declarations;
    if(!d || !d->functions || !d->modules || function>=module->function_count) return false;
    uint32_t ordinal=d->functions[function].module;
    if(ordinal>=d->module_count) return false;
    const XrXirSourceModule *view=&d->modules[ordinal];
    return view->name && view->name_length==sizeof(XIR_PRELUDE_CANONICAL)-1 &&
        !memcmp(view->name,XIR_PRELUDE_CANONICAL,view->name_length);
}
/* A binding push and its lexical cleanup registration are adjacent. Without
 * this pair an external Checked body could lose a restore on early transfer. */
static bool task_binding_cleanup(const XrXirModule *module,const XrXirInstruction *registration) {
    if(registration->op!=XR_XIR_CLEANUP_REGISTER || registration->immediate<0 ||
        (uint64_t)registration->immediate>=module->function_count) return false;
    const XrXirFunction *body=&module->functions[registration->immediate];
    return body->instruction_count==2 && body->instructions && body->instructions[0].op==XR_XIR_TASK_LOCAL_POP &&
        body->instructions[1].op==XR_XIR_RETURN && !body->parameter_count && body->result==XR_XIR_UNIT;
}
static XrXirStatus instruction_shape(const XrXirFunction *function,
                                    const XrXirInstruction *op,XrXirStage stage,VerifyContext *context) {
    const XrXirModule *module=context->module;
    XrXirCompileContext *remaining=&context->remaining;
    const XrXirConstruction *construction=context->construction;
    if (op->op <= XR_XIR_INVALID || op->op >= XR_XIR_OP_COUNT)
        return XR_XIR_BAD_STRUCTURE;
    const uint32_t instruction_index=context->location.instruction;
    const XrXirBlock *block=&function->blocks[context->location.block];
    if((op->op==XR_XIR_CONTEXT_CAPTURE || (op->op==XR_XIR_CLASS_NEW && xir_context_type(module->types,op->type))) &&
        !function_in_prelude(module,context->location.function)) return XR_XIR_BAD_STRUCTURE;
    bool binding_push=op->op==XR_XIR_TASK_LOCAL_PUSH || op->op==XR_XIR_CONTEXT_SPREAD;
    if(binding_push && (instruction_index+1>=block->first+block->count ||
        !task_binding_cleanup(context->module,&function->instructions[instruction_index+1]))) return XR_XIR_BAD_STRUCTURE;
    if(task_binding_cleanup(context->module,op) && (instruction_index==block->first ||
        (function->instructions[instruction_index-1].op!=XR_XIR_TASK_LOCAL_PUSH &&
         function->instructions[instruction_index-1].op!=XR_XIR_CONTEXT_SPREAD)))
        return XR_XIR_BAD_STRUCTURE;
    if(op->op==XR_XIR_TASK_LOCAL_POP && (!context->module->declarations ||
        !context->module->declarations->functions[context->location.function].cleanup_owner ||
        instruction_index || function->instruction_count!=2 || function->instructions[1].op!=XR_XIR_RETURN ||
        function->parameter_count || function->result!=XR_XIR_UNIT)) return XR_XIR_BAD_STRUCTURE;
    if(op->op==XR_XIR_CELL_TAKE||op->op==XR_XIR_VALUE_TAKE||op->op==XR_XIR_CELL_NEW_TAKE||op->op==XR_XIR_CELL_WRITE_TAKE) {
        if(op->immediate||op->targets[0]||op->targets[1]||op->type_arguments[0]||op->type_arguments[1])
            return XR_XIR_BAD_STRUCTURE;
        if(op->op==XR_XIR_CELL_NEW_TAKE&&!xr_xir_type_is_cell(module->types,op->type))return XR_XIR_BAD_TYPE;
        if(op->op!=XR_XIR_CELL_NEW_TAKE&&xr_xir_type_is_cell(module->types,op->type))return XR_XIR_BAD_TYPE;
    }
    if (op->op>=XR_XIR_PTR_NULL && op->op<=XR_XIR_PTR_EQ &&
        (op->targets[0] || op->targets[1] || op->type_arguments[0] || op->type_arguments[1] ||
         (op->op==XR_XIR_PTR_EQ?(op->immediate<0 || op->immediate>1):op->immediate!=0) ||
         ((op->op==XR_XIR_PTR_STORE || op->op==XR_XIR_PTR_COPY) && op->args[1]!=3)))
        return XR_XIR_BAD_STRUCTURE;

    if (op->op == XR_XIR_INDEX_CHECK && (op->immediate || op->targets[0] || op->targets[1] ||
        op->type_arguments[0] || op->type_arguments[1])) return XR_XIR_BAD_STRUCTURE;
    const OpRule *rule = &op_rules[op->op];
    if (!(rule->stages & stage))
        return XR_XIR_BAD_STAGE;
    XrXirStatus declared = declaration_instruction(function, op, module,construction);
    if (declared != XR_XIR_OK) return declared;
    if(op->op==XR_XIR_SLOT_GROUP_INIT) {
        XrXirStatus grouped=slot_group_shape(function,op,module);
        if(grouped!=XR_XIR_OK)return grouped;
    }
    bool range = xr_xir_op_uses_operand_table(op->op);
    if (range && (op->args[1] > 65536u+xr_xir_op_is_scoped_spawn(op->op) || op->args[0] > function->operand_count ||
        op->args[1] > function->operand_count - op->args[0] || (!op->args[1] && op->args[0])))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus scope_status=task_scope_shape(function,op,context);
    if(scope_status!=XR_XIR_OK)return scope_status;
    if (op->op == XR_XIR_CALL_INTRINSIC) {
        const XrNativeIntrinsicDeclaration *call = xr_xir_intrinsic(op->immediate);
        XrXirType result;
        if (!call || call->member->parameter_count == UINT32_MAX ||
            op->args[1] != call->member->parameter_count + 1)
            return XR_XIR_BAD_STRUCTURE;
        if (!xr_xir_intrinsic_type(call->member->result, &result) || op->type != result)
            return XR_XIR_BAD_TYPE;
    }
    if (xr_xir_op_is_atomic(op->op) && op->op != XR_XIR_ATOMIC_NEW) {
        uint32_t required = xr_xir_atomic_required_operands(op->op);
        uint32_t maximum = required + (op->op != XR_XIR_ATOMIC_TO_STRING);
        if (op->args[1] < required || op->args[1] > maximum) return XR_XIR_BAD_STRUCTURE;
    }
    if (op->op==XR_XIR_PANIC_REPLACED_ERROR &&
        (!xr_xir_type_is_nullable(module->types,op->type) || xr_xir_nullable_element(module->types,op->type)!=XR_XIR_ERROR))
        return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_JSON_DECODE_SCALAR && op->args[1] != 1) return XR_XIR_BAD_STRUCTURE;
    if ((xr_xir_op_json_materialized_decode(op->op) || op->op == XR_XIR_JSON_PARSE_WITH_REST) &&
        (op->args[1] != 2 || op->immediate || op->targets[0] ||
            op->targets[1] || op->type_arguments[0] || op->type_arguments[1])) return XR_XIR_BAD_STRUCTURE;
    if (op->op == XR_XIR_PHI && (!op->args[1] || op->args[1] % 2)) return XR_XIR_BAD_STRUCTURE;
    if ((op->op == XR_XIR_MAP_SET || op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_STRING_INDEX_OF || op->op == XR_XIR_STRING_REPLACE || op->op == XR_XIR_BYTE_ARRAY_REPEAT || op->op == XR_XIR_RANGE_CHECK) && op->args[1] != 3) return XR_XIR_BAD_STRUCTURE;
    if (op->op == XR_XIR_STRING_RUNES) {
        if (op->args[1] || op->immediate || op->targets[0] || op->targets[1] ||
            op->type_arguments[0] || op->type_arguments[1]) return XR_XIR_BAD_STRUCTURE;
        const XrXirTypeNode *iterator = xr_xir_type_node(module->types, op->type);
        if (!iterator || iterator->kind != XR_XIR_TYPE_ITERATOR || iterator->element != XR_XIR_RUNE ||
            iterator->result != XR_XIR_NEVER) return XR_XIR_BAD_TYPE;
    }
    if (op->op==XR_XIR_STRING_COPY_BYTES || op->op==XR_XIR_STRING_REPLACE) {
        if (op->targets[0] || op->targets[1] || op->type_arguments[0] || op->type_arguments[1] ||
            op->immediate<0 || op->immediate>(op->op==XR_XIR_STRING_REPLACE ? 1 : 0) ||
            (op->op==XR_XIR_STRING_COPY_BYTES && op->args[1])) return XR_XIR_BAD_STRUCTURE;
        if (op->op==XR_XIR_STRING_COPY_BYTES &&
            (!xr_xir_type_is_array(module->types,op->type) || xr_xir_array_element(module->types,op->type)!=XR_XIR_U8))
            return XR_XIR_BAD_TYPE;
    }
    uint32_t caller_id = (uint32_t) (function - module->functions);
    if (op->op == XR_XIR_PROTECTED_SLOT_NEW || op->op == XR_XIR_PROTECTED_SLOT_READ || op->op == XR_XIR_PROTECTED_SLOT_REF) {
        if (op->args[0] >= (uint64_t)function->parameter_count + function->instruction_count) return XR_XIR_BAD_VALUE;
        XrXirType storage = op->op == XR_XIR_PROTECTED_SLOT_NEW ? op->type : xr_xir_operand_type(function, op->args[0]);
        if (op->op == XR_XIR_PROTECTED_SLOT_REF) {
            if (!xr_xir_type_is_cell(module->types, op->type) || instruction_index + 1 >= block->first + block->count)
                return XR_XIR_BAD_TYPE;
            const XrXirInstruction *use = op + 1;
            if (use->op != XR_XIR_CALL_INDIRECT || use->args[1] != 1 || !function->operands ||
                use->args[0] >= function->operand_count ||
                function->operands[use->args[0]] != function->parameter_count + instruction_index ||
                use->immediate < 0 || (uint64_t)use->immediate >= (uint64_t)function->parameter_count + instruction_index)
                return XR_XIR_BAD_STRUCTURE;
            const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
                xr_xir_operand_type(function, (uint32_t)use->immediate));
            if (!signature || signature->parameter_count != 1 || !signature->parameters ||
                signature->parameters[0].mode != XR_PARAM_REF || signature->parameters[0].escaping ||
                signature->parameters[0].type != op->type || signature->element != XR_XIR_NEVER ||
                (signature->flags & (XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_REST)))
                return XR_XIR_BAD_TYPE;
        }
        const XrXirDeclarations *decls = module->declarations;
        if (op->args[1] || op->immediate || op->targets[0] || op->targets[1] ||
            op->type_arguments[0] || op->type_arguments[1] || !decls || !decls->functions || !decls->modules ||
            decls->functions[caller_id].module >= decls->module_count ||
            !xir_native_nominal_identity(module->types, storage, XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE))
            return XR_XIR_BAD_STRUCTURE;
        const XrXirSourceModule *owner = &decls->modules[decls->functions[caller_id].module];
        if (owner->lexical_scope || !owner->name || owner->name_length != sizeof(XR_NATIVE_PROTECTED_SLOT_MODULE) - 1 ||
            memcmp(owner->name, XR_NATIVE_PROTECTED_SLOT_MODULE, owner->name_length)) return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_INVOKE_JSON_PARSE &&
        !xir_json_codec_site_at(construction, caller_id, instruction_index))
        return XR_XIR_BAD_STRUCTURE;
    if (op->op == XR_XIR_CALL_DEFAULT || op->op == XR_XIR_INVOKE_DEFAULT) {
        XrXirStatus status = xir_compile_default_call_verify(remaining, module, construction, caller_id, op, context->control);
        if (status != XR_XIR_OK) return status;
    }
    if (op->op == XR_XIR_CALL_REQUIREMENT) {
        XrXirStatus status = requirement_shape(function, op, module, remaining);
        if (status != XR_XIR_OK) return status;
    }
    if ((op->op == XR_XIR_CELL_NEW || op->op == XR_XIR_CELL_PROJECT) &&
        (!module->declarations || !xr_xir_type_is_cell(module->types, op->type))) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_CELL_READ && xr_xir_type_is_cell(module->types, op->type)) return XR_XIR_BAD_TYPE;
    if ((op->op == XR_XIR_NULLABLE_NONE || op->op == XR_XIR_NULLABLE_SOME) &&
        !xr_xir_type_is_nullable(module->types, op->type)) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_I64_TRY_PARSE || op->op == XR_XIR_F64_TRY_PARSE ||
        op->op == XR_XIR_BOOL_TRY_PARSE) {
        XrXirType scalar = op->op == XR_XIR_I64_TRY_PARSE ? XR_XIR_I64
            : op->op == XR_XIR_BOOL_TRY_PARSE ? XR_XIR_BOOL : XR_XIR_F64;
        if (xr_xir_nullable_element(module->types, op->type) != scalar) return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_CLASS_METHOD_REF) {
        if(op->args[0]>=(uint64_t)function->parameter_count+context->location.instruction)return XR_XIR_BAD_VALUE;
        XirClassMethodTarget target={0};
        XrXirStatus status=xir_compile_class_method_site(module,context->location.function,context->location.instruction,
            xr_xir_operand_type(function,op->args[0]),&target,context->control);
        if(status!=XR_XIR_OK)return status;
    }
    if (xr_xir_op_references_function(op->op)) {
        XrXirStatus status=instruction_direct_call_shape(function,op,context);
        if (status!=XR_XIR_OK) return status;
    }
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        if (op->immediate < 0 || (uint64_t) op->immediate >= (uint64_t) function->parameter_count + function->instruction_count)
            return XR_XIR_BAD_VALUE;
        XrXirType type = xr_xir_operand_type(function, (uint32_t) op->immediate);
        const XrXirTypeNode *signature = xr_xir_callable_signature(module->types, type);
        if (!signature || signature->parameter_count != op->args[1] || signature->result != op->type)
            return XR_XIR_BAD_TYPE;
    }
    if ((rule->result == RULE_UNIT && op->type != XR_XIR_UNIT) ||
        (rule->result == RULE_BOOL && op->type != XR_XIR_BOOL) ||
        (rule->result == RULE_I64 && op->type != XR_XIR_I64) ||
        (rule->result == RULE_NUMBER && !xr_xir_type_is_number(op->type)) ||
        (rule->result == RULE_FLOAT && !xr_xir_float_bits(op->type)) ||
        (rule->result == RULE_INTEGER && !xr_xir_type_is_integer(op->type)) ||
        (rule->result == RULE_OWNED && (!xr_xir_type_is_owned(module->types, op->type) || !xr_xir_type_in_context(module, caller_id, op->type))) ||
        (rule->result == RULE_STRING && op->type != XR_XIR_STRING) ||
        (rule->result == RULE_RUNE && op->type != XR_XIR_RUNE) ||
        (rule->result == RULE_PANIC && op->type != XR_XIR_UNIT && op->type != XR_XIR_PANIC_INFO) ||
        (rule->result == RULE_ATOMIC && !xr_xir_type_is_atomic(module->types, op->type)) ||
        (rule->result == RULE_ARRAY && (!xr_xir_type_is_array(module->types, op->type) ||
            !xr_xir_type_in_context(module, caller_id, op->type))) ||
        (rule->result == RULE_ROOT && ((!xr_xir_type_is_array(module->types, op->type) &&
            !xr_xir_type_is_nominal(module->types, op->type) && !xr_xir_type_is_map(module->types, op->type) &&
            !xr_xir_type_is_set(module->types, op->type)) || !xr_xir_type_in_context(module, caller_id, op->type))) ||
        (rule->result == RULE_NOMINAL && !xr_xir_type_is_nominal(module->types, op->type)) ||
        (rule->result == RULE_ERROR_BOUND && !xr_xir_error_bound_accepts(module->types, op->type, XR_XIR_ERROR)) ||
        (rule->result == RULE_VALUE && !((op->op == XR_XIR_SLOT_LOAD || op->op == XR_XIR_TUPLE_FIELD || op->op == XR_XIR_CELL_READ || op->op == XR_XIR_ENUM_GET || op->op==XR_XIR_CHANNEL_RECV_OR || op->op==XR_XIR_NULLABLE_UNWRAP || op->op==XR_XIR_THREAD_JOIN) && op->type == XR_XIR_UNIT) &&
            !xr_xir_type_in_context(module, caller_id, op->type)) ||
        (rule->result == RULE_SCALAR && !scalar(op->type)))
        return XR_XIR_BAD_TYPE;
    uint32_t operands = operand_count(function, op, module);
    for (uint32_t i = range || op->op == XR_XIR_ENUM_GET || op->op == XR_XIR_INVOKE_DEFAULT ? 2 : operands; i < 2; ++i)
        if (op->args[i])
            return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < rule->edges; ++i)
        if (!op->targets[i] || op->targets[i] >= function->block_count)
            return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = (op->op == XR_XIR_CALL_REQUIREMENT || op->op == XR_XIR_CALL_DEFAULT) ? 2 : rule->edges; i < 2; ++i)
        if (op->targets[i])
            return XR_XIR_BAD_STRUCTURE;
    if (!xr_xir_op_uses_type_arguments(op->op) &&
        (op->type_arguments[0] || op->type_arguments[1])) return XR_XIR_BAD_STRUCTURE;
    if (op->op == XR_XIR_CONST_BOOL || op->op == XR_XIR_LOCAL_UNINIT || op->op == XR_XIR_EQUAL || op->op == XR_XIR_NULLABLE_IS_SOME) {
        if (op->immediate != 0 && op->immediate != 1)
            return XR_XIR_BAD_TYPE;
    } else if (op->op == XR_XIR_CONST_RUNE) {
        if (!xr_xir_rune_payload_valid(op->immediate)) return XR_XIR_BAD_TYPE;
    } else if (op->op == XR_XIR_CONST_INT) {
        if (!xr_xir_integer_payload_valid(op->type, op->immediate)) return XR_XIR_BAD_TYPE;
    } else if (op->op == XR_XIR_CONST_FLOAT) {
        if (!xr_xir_float_constant_payload_valid(op->type, op->immediate)) return XR_XIR_BAD_TYPE;
    } else if (op->op == XR_XIR_OUTPUT || op->op == XR_XIR_WRITE_STREAM) {
        if (op->immediate != 1 && op->immediate != 2) return XR_XIR_BAD_STRUCTURE;
    } else if (op->op == XR_XIR_CLOCK_NANOS) {
        if (op->immediate < XR_XIR_CLOCK_REALTIME || op->immediate > XR_XIR_CLOCK_MONOTONIC)
            return XR_XIR_BAD_STRUCTURE;
    } else if (op->op == XR_XIR_VIEW_NEW || op->op==XR_XIR_VIEW_REBORROW) {
        if (op->immediate!=0 && op->immediate!=1) return XR_XIR_BAD_STRUCTURE;
    } else if (op->op == XR_XIR_CELL_STRING_APPEND || op->op==XR_XIR_STRING_REPLACE) {
        if (op->immediate != 0 && op->immediate != 1) return XR_XIR_BAD_STRUCTURE;
    } else if (op->op == XR_XIR_CLEANUP_LEAVE || op->op == XR_XIR_CLEANUP_ERROR) {
        if (op->immediate < 0 || (uint64_t)op->immediate > function->instruction_count) return XR_XIR_BAD_STRUCTURE;
    } else if (op->op != XR_XIR_CONST_INT && op->op != XR_XIR_CLEANUP_REGISTER && op->op != XR_XIR_CALL && op->op != XR_XIR_CALL_INTRINSIC &&
               op->op != XR_XIR_FUNCTION_REF && op->op!=XR_XIR_CLASS_METHOD_REF && !xr_xir_op_is_spawn(op->op) && op->op!=XR_XIR_SCOPE_BEGIN && op->op!=XR_XIR_SCOPE_JOIN && op->op!=XR_XIR_CHANNEL_SELECT && op->op != XR_XIR_GENERATOR_NEW && op->op != XR_XIR_INVOKE && op->op != XR_XIR_INVOKE_INDIRECT &&
               op->op != XR_XIR_INVOKE_RESULT && op->op != XR_XIR_INVOKE_ERROR && op->op != XR_XIR_INVOKE_DISCARD && op->op != XR_XIR_CALL_INDIRECT &&
               op->op != XR_XIR_CONST_STRING && op->op != XR_XIR_MAP_LITERAL && op->op != XR_XIR_SLOT_LOAD &&
               op->op != XR_XIR_SLOT_INIT && op->op != XR_XIR_SLOT_STORE && op->op != XR_XIR_SLOT_GROUP_INIT &&
               op->op != XR_XIR_SLOT_PLACE && op->op != XR_XIR_FIELD_PLACE && op->op != XR_XIR_STRUCT_GET && op->op != XR_XIR_STRUCT_SET &&
               op->op != XR_XIR_CLASS_GET && op->op != XR_XIR_CLASS_SET && op->op != XR_XIR_TUPLE_FIELD &&
               op->op != XR_XIR_ENUM_NEW && op->op != XR_XIR_ENUM_GET && op->op != XR_XIR_ERROR_IS &&
               op->op != XR_XIR_DATA_UNION_IS && op->immediate) {
        return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}

static XrXirStatus type_use_context(VerifyContext *context, uint32_t function, XrXirType type) {
    XrXirProofContext proof = {context->module, {XR_XIR_CONTEXT_FUNCTION,function,0}};
    XrXirStatus status = xr_xir_compile_type_use_verify_scratch(&context->remaining, &proof, type, &context->scratch);
    /* Naming checks for substituted types are discharged by original-definition
     * verification and complete correspondence before this module can publish. */
    if (status!=XR_XIR_OK) return status;
    if (type==XR_XIR_BUFFER_STORAGE && !xir_buffer_storage_scope(context->module->declarations,function)) return XR_XIR_BAD_TYPE;
    if (xir_effect_evidence_is_closed(context->module) || context->literal_type_names) return status;
    return xir_type_result_access(&context->remaining, context->module, function, type, &context->pending, &context->result_access);
}

/* An implicit default can carry a public enum named in the owning signature.
 * This checks the actual binding and its substitution without adding an
 * import or giving ordinary instructions access to the declaration. */
static XrXirStatus instruction_type_use_context(VerifyContext *context, const XrXirFunction *body,
    uint32_t function, const XrXirInstruction *op) {
    XrXirStatus status = type_use_context(context, function, op->type);
    if (status != XR_XIR_BAD_TYPE ||
        (op->op != XR_XIR_CALL_DEFAULT && op->op != XR_XIR_INVOKE_DEFAULT && op->op != XR_XIR_INVOKE_RESULT))
        return status;

    const XrXirModule *module = context->module;
    const XrXirTypes *types = module->types;
    if (!xr_xir_type_is_enum(types, op->type) || !types->nominals->declarations) return status;
    const XrXirTypeNode *type = xr_xir_type_node(types, op->type);
    const XrXirNominalDeclaration *nominal = &types->nominals->declarations[type->nominal.declaration];
    if (!nominal->exported || nominal->parameter_count || nominal->field_count || nominal->native.native_id)
        return status;

    const XrXirInstruction *call = op;
    if (op->op == XR_XIR_INVOKE_RESULT) {
        uint32_t block = context->location.block;
        if (op->immediate < 0 || (uint64_t)op->immediate >= context->location.instruction ||
            context->location.instruction != body->blocks[block].first) return status;
        call = &body->instructions[op->immediate];
        if (call->op != XR_XIR_INVOKE_DEFAULT || call->type != op->type || call->targets[0] != block)
            return status;
    }

    status = xir_compile_default_call_verify(&context->remaining, module, context->construction, function, call, context->control);
    if (status != XR_XIR_OK) return status;
    const uint32_t *identity = xr_xir_default_identity(call);
    if (module->functions[identity[0]].parameters[identity[1]] != op->type) return XR_XIR_BAD_TYPE;
    for (uint32_t i = 0; i < call->type_arguments[1]; ++i) {
        XrXirType argument = module->generics[function].arguments[call->type_arguments[0] + i];
        status = type_use_context(context, function, argument);
        if (status != XR_XIR_OK) return status;
    }
    return type_use_context(context, identity[0], op->type);
}

/* The module declaration pass proves signatures in their function contexts.
 * Naming and access remain ordered with the function's structural checks. */
static XrXirStatus signature_type_use_context(VerifyContext *context, uint32_t function,
    XrXirType type, bool constraints_proved) {

    if (!constraints_proved) return type_use_context(context, function, type);
    if (type==XR_XIR_BUFFER_STORAGE && !xir_buffer_storage_scope(context->module->declarations,function)) return XR_XIR_BAD_TYPE;
    if (xir_effect_evidence_is_closed(context->module) || context->literal_type_names) return XR_XIR_OK;
    return xir_type_result_access(&context->remaining, context->module,
        function, type, &context->pending, &context->result_access);
}
static XrXirStatus function_shape(const XrXirFunction *function, XrXirStage stage,
                                 VerifyContext *context, bool signature_constraints_proved) {
    if (!spend_count(&context->remaining.limits.parameters, function->parameter_count) ||
        !spend_count(&context->remaining.limits.blocks, function->block_count) ||
        !spend_count(&context->remaining.limits.instructions, function->instruction_count))
        return XR_XIR_BUDGET;
    uint64_t bytes = sizeof(*function) + (uint64_t) function->name_length +
        (uint64_t) function->parameter_count * sizeof(*function->parameters) +
        (uint64_t) function->consume_parameter_count * sizeof(*function->consume_parameters) +
        (uint64_t) function->escaping_parameter_count * sizeof(*function->escaping_parameters) +
        (uint64_t) function->block_count * sizeof(*function->blocks) +
        (uint64_t) function->operand_count * sizeof(*function->operands) +
        (uint64_t) function->instruction_count * sizeof(*function->instructions);
    if (!(bytes <= SIZE_MAX) || bytes > SIZE_MAX)
        return XR_XIR_BUDGET;
    uint32_t native_index=(uint32_t)(function-context->module->functions);
    const XrXirFunctionIdentity *identity = context->module->declarations ?
        &context->module->declarations->functions[native_index] : NULL;
    bool native = identity && identity->native_callable;
    bool package = identity && (identity->promises & XR_XIR_FUNCTION_PACKAGE_C);
    if (package && (function->block_count || function->blocks || function->instruction_count ||
        function->instructions || function->operand_count || function->operands ||
        function->error_type != XR_XIR_NEVER || function->consume_parameter_count ||
        function->escaping_parameter_count || function->parameter_count != 1 ||
        !function->parameters || function->parameters[0] != XR_XIR_I64 || function->result != XR_XIR_I64))
        return XR_XIR_BAD_STRUCTURE;
    if (native) {
        XrXirStatus status=xir_native_callable_verify(context->module,native_index);
        if (status!=XR_XIR_OK) return status;
    }
    if (!function->name || !function->name_length || (!native && !package && (!function->blocks ||
        !function->block_count || !function->instructions || !function->instruction_count)) ||
        (function->parameter_count && !function->parameters) ||
        (function->operand_count && !function->operands) || (!function->operand_count && function->operands) ||
        function->parameter_count > 65536 ||
        function->parameter_count > UINT32_MAX - function->instruction_count)
        return XR_XIR_BAD_STRUCTURE;
    if(function->consume_parameter_count>function->parameter_count ||
        (function->consume_parameter_count==0)!=(function->consume_parameters==NULL))return XR_XIR_BAD_STRUCTURE;
    for(uint32_t p=0;p<function->consume_parameter_count;++p) {
        uint32_t ordinal=function->consume_parameters[p];
        if(ordinal>=function->parameter_count || (p&&function->consume_parameters[p-1]>=ordinal))
            return XR_XIR_BAD_STRUCTURE;
        if(xr_xir_type_is_cell(context->module->types,function->parameters[ordinal]))return XR_XIR_BAD_TYPE;
        uint32_t borrowed=0;
        XrXirStatus status=xr_xir_compile_view_type_flags(&context->remaining,context->module->types,
            function->parameters[ordinal],&borrowed);
        if(status!=XR_XIR_OK)return status;
        if(borrowed)return XR_XIR_BAD_TYPE;
    }
    if(function->escaping_parameter_count>function->parameter_count ||
        (function->escaping_parameter_count==0)!=(function->escaping_parameters==NULL))return XR_XIR_BAD_STRUCTURE;
    for(uint32_t p=0;p<function->escaping_parameter_count;++p) {
        uint32_t ordinal=function->escaping_parameters[p];
        if(ordinal>=function->parameter_count || (p&&function->escaping_parameters[p-1]>=ordinal))
            return XR_XIR_BAD_STRUCTURE;
        if(!xr_xir_callable_signature(context->module->types,function->parameters[ordinal]) ||
            xr_xir_type_is_c_callable(context->module->types,function->parameters[ordinal]))return XR_XIR_BAD_TYPE;
    }
    uint32_t function_id = (uint32_t) (function - context->module->functions);
    if (xr_xir_function_is_generator(context->module,function_id) &&
        (!xr_xir_type_node(context->module->types,function->result) ||
         xr_xir_type_node(context->module->types,function->result)->kind!=XR_XIR_TYPE_ITERATOR)) return XR_XIR_BAD_TYPE;
    if (xr_xir_type_is_cell(context->module->types, function->result)) return XR_XIR_BAD_TYPE;
    if (function->result != XR_XIR_UNIT && !xr_xir_type_in_context(context->module, function_id, function->result))
        return XR_XIR_BAD_TYPE;
    XrXirStatus visibility = signature_type_use_context(context, function_id, function->result, signature_constraints_proved);
    if (visibility != XR_XIR_OK) return visibility;

    if (memchr(function->name, 0, function->name_length))
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t p = 0; p < function->parameter_count; ++p) {

        if (!xr_xir_type_in_context(context->module, function_id, function->parameters[p]))
            return XR_XIR_BAD_TYPE;
        visibility = signature_type_use_context(context, function_id, function->parameters[p], signature_constraints_proved);
        if (visibility != XR_XIR_OK) return visibility;
        /* A cell parameter is a ref parameter or a closure capture, both internal to the module
         * graph; it needs the declaration table to know which functions are entries. */
        if (xr_xir_type_is_cell(context->module->types, function->parameters[p]) && !context->module->declarations)
            return XR_XIR_BAD_TYPE;
    }
    /* For builtin IDs the type proof sees a fixed function, scope and
     * constraint environment. The default-call exception needs a constructed
     * enum and must never authorize a different instruction. */
    _Static_assert(XR_XIR_CONSTRUCTED_TYPE_BASE >= 32u, "builtin proof mask overlaps constructed types");
    uint32_t proved_builtins = 0;
    uint32_t end = 0, operand_end = 0, type_end = 0;
    for (uint32_t b = 0; b < function->block_count; ++b) {
        context->location.block = b;
        const XrXirBlock *block = &function->blocks[b];
        if (!block->count || block->first != end ||
            block->count > function->instruction_count - end ||
            block->panic >= function->block_count || (block->panic && (block->panic == b || !b)))
            return XR_XIR_BAD_STRUCTURE;
        end += block->count;
        for (uint32_t i = block->first; i < end; ++i) {
            context->location.instruction = i;

            const XrXirInstruction *op = &function->instructions[i];
            uint32_t id = (uint32_t)op->type;
            uint32_t bit = id < 32u ? UINT32_C(1) << id : 0;
            if (!(proved_builtins & bit)) {
                visibility = instruction_type_use_context(context, function, function_id, op);
                if (visibility != XR_XIR_OK) return visibility;
                proved_builtins |= bit;
            }

            XrXirStatus status = instruction_shape(function,op,stage,context);
            if (status != XR_XIR_OK)
                return status;

            if (xr_xir_op_uses_type_arguments(op->op) && op->type_arguments[1]) {
                if (op->type_arguments[0] != type_end) return XR_XIR_BAD_STRUCTURE;
                type_end += op->type_arguments[1];
            }
            if (xr_xir_op_uses_operand_table(op->op) && op->args[1]) {
                if (op->args[0] != operand_end) return XR_XIR_BAD_STRUCTURE;
                operand_end += op->args[1];
            }
            if (op->op == XR_XIR_PHI && (!b || (i != block->first && function->instructions[i - 1].op != XR_XIR_PHI)))
                return XR_XIR_BAD_STRUCTURE;
            if (op_rules[op->op].terminal != (i == end - 1))
                return XR_XIR_BAD_STRUCTURE;
        }
    }
    uint32_t type_count = context->module->generics ? context->module->generics[function_id].argument_count : 0;
    return end == function->instruction_count && operand_end == function->operand_count && type_end == type_count ?
        XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}

static XrXirStatus graph_allocate(Graph *graph, const XrXirFunction *function,
                                VerifyContext *context) {
    uint64_t blocks = function->block_count;
    graph->words = (uint32_t) ((blocks + 63) / 64);
    uint64_t bytes = (uint64_t) function->instruction_count * sizeof(uint32_t) +
        blocks * (9 * sizeof(uint32_t) + sizeof(uint8_t)) +
        (blocks + 1) * graph->words * sizeof(uint64_t);
    if ((bytes > SIZE_MAX) || bytes > SIZE_MAX || blocks > UINT32_MAX / 3)
        return XR_XIR_BUDGET;
    /* Wider arrays come first for alignment. A new function gets no facts
     * from its predecessor, even when their storage has the same shape. */

    if (bytes > context->graph_capacity) {
        xr_compile_resources_free(context->graph_storage);
        context->graph_storage = NULL; context->graph_capacity = 0;
        XrXirStatus status = XR_XIR_OK;
        context->graph_storage = xir_compile_alloc(&context->remaining, (size_t)bytes, &status);
        if (!context->graph_storage) return status;
        context->graph_capacity = (size_t)bytes;
    }
    graph->storage = context->graph_storage;
    graph->dominators = graph->storage;
    graph->meet = graph->dominators + (size_t) blocks * graph->words;
    graph->owner = (uint32_t *) (graph->meet + graph->words);
    graph->queue = graph->owner + function->instruction_count;
    graph->head = graph->queue + blocks;
    graph->fault_head = graph->head + blocks;
    graph->predecessor = graph->fault_head + blocks;
    graph->next = graph->predecessor + blocks * 3;
    graph->reachable = (uint8_t *) (graph->next + blocks * 3);
    /* Only these bytes are read before current graph construction writes them.
     * Every owner, edge, nonentry dominator and meet row is assigned in full.
     * The entry queue slot and all words of its dominator row start afresh. */

    memset(graph->reachable, 0, (size_t)blocks);
    memset(graph->dominators, 0, (size_t)graph->words * sizeof(*graph->dominators));
    graph->queue[0] = 0;
    return XR_XIR_OK;
}

static const XrXirInstruction *terminator(const XrXirFunction *function, uint32_t block) {
    const XrXirBlock *range = &function->blocks[block];
    return &function->instructions[range->first + range->count - 1];
}

static XrXirStatus graph_connect(Graph *graph, const XrXirFunction *function) {
    uint32_t edge = 0;
    for (uint32_t b = 0; b < function->block_count; ++b)
        graph->head[b] = graph->fault_head[b] = UINT32_MAX;
    for (uint32_t b = 0; b < function->block_count; ++b) {
        const XrXirBlock *block = &function->blocks[b];

        for (uint32_t i = block->first; i < block->first + block->count; ++i)
            graph->owner[i] = b;
        const XrXirInstruction *op = terminator(function, b);
        for (uint32_t i = 0; i < op_rules[op->op].edges; ++i) {
            uint32_t target = op->targets[i];
            graph->predecessor[edge] = b;
            graph->next[edge] = graph->head[target];
            graph->head[target] = edge++;
        }
        if (block->panic) {
            graph->predecessor[edge] = b;
            graph->next[edge] = graph->fault_head[block->panic];
            graph->fault_head[block->panic] = edge++;
        }
    }
    uint32_t front = 0, count = 1;
    graph->reachable[0] = 1;
    while (front < count) {

        uint32_t block = graph->queue[front++];
        const XrXirInstruction *op = terminator(function, block);
        for (uint32_t i = 0; i <= op_rules[op->op].edges; ++i) {
            uint32_t target = i < op_rules[op->op].edges ? op->targets[i] : function->blocks[block].panic;
            if (target && !graph->reachable[target]) {
                graph->reachable[target] = 1;
                graph->queue[count++] = target;
            }
        }
    }
    if (count != function->block_count)
        return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}

/* Reachability has already visited every current block. Reuse its bytes
 * for DFS colors and the queue for an active stack followed by finished
 * reverse postorder. The two regions never overlap, and no fact escapes this
 * function's scratch storage or survives the next graph allocation. */
static XrXirStatus graph_reverse_postorder(Graph *graph, const XrXirFunction *function) {

    if (function->block_count <= 2) return XR_XIR_OK;

    uint32_t top = 1, write = function->block_count;
    graph->reachable[0] = 2;
    for (;;) {

        if (!top) break;

        if (top > write) return XR_XIR_BAD_STRUCTURE;
        uint32_t block = graph->queue[top - 1];
        if (block >= function->block_count) return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *op = terminator(function, block);
        uint32_t target = 0;
        for (uint32_t i = 0; i <= op_rules[op->op].edges; ++i) {

            target = i < op_rules[op->op].edges ? op->targets[i] : function->blocks[block].panic;
            if (target >= function->block_count) return XR_XIR_BAD_STRUCTURE;
            if (target && graph->reachable[target] == 1) break;
            target = 0;
        }
        if (target) {

            if (top >= write) return XR_XIR_BAD_STRUCTURE;
            graph->reachable[target] = 2;
            graph->queue[top++] = target;
        } else {

            --top;
            graph->queue[--write] = block;
            graph->reachable[block] = 3;
        }
    }

    return !write && !graph->queue[0] ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}

static XrXirStatus graph_dominators(Graph *graph, const XrXirFunction *function) {
    XrXirStatus status = graph_reverse_postorder(graph, function);
    if (status != XR_XIR_OK) return status;
    graph->dominators[0] = 1;
    for (uint32_t b = 1; b < function->block_count; ++b) {

        for (uint32_t w = 0; w < graph->words; ++w)
            graph->dominators[(size_t) b * graph->words + w] = UINT64_MAX;
    }
    bool changed;
    do {
        changed = false;
        for (uint32_t position = 1; position < function->block_count; ++position) {

            uint32_t b = position;
            if (function->block_count > 2) {

                b = graph->queue[position];
                if (!b || b >= function->block_count) return XR_XIR_BAD_STRUCTURE;
            }

            for (uint32_t w = 0; w < graph->words; ++w)
                graph->meet[w] = UINT64_MAX;
            for (uint32_t edge = graph->head[b]; edge != UINT32_MAX; edge = graph->next[edge]) {

                size_t offset = (size_t) graph->predecessor[edge] * graph->words;
                for (uint32_t w = 0; w < graph->words; ++w)
                    graph->meet[w] &= graph->dominators[offset + w];
            }
            for (uint32_t edge = graph->fault_head[b]; edge != UINT32_MAX; edge = graph->next[edge]) {

                uint32_t from = graph->predecessor[edge];
                size_t offset = (size_t) from * graph->words;
                for (uint32_t w = 0; w < graph->words; ++w)
                    graph->meet[w] &= graph->dominators[offset + w] &
                        ~(w == from / 64 ? UINT64_C(1) << (from % 64) : 0);
            }
            graph->meet[b / 64] |= UINT64_C(1) << (b % 64);
            size_t offset = (size_t) b * graph->words;
            for (uint32_t w = 0; w < graph->words; ++w) {
                if (graph->dominators[offset + w] != graph->meet[w])
                    changed = true;
                graph->dominators[offset + w] = graph->meet[w];
            }
        }
    } while (changed);
    return XR_XIR_OK;
}

static XrXirStatus value_use(const XrXirFunction *function, const Graph *graph,
                            uint32_t instruction, uint32_t value, XrXirType expected) {
    if (value < function->parameter_count)
        return function->parameters[value] == expected ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    uint32_t definition = value - function->parameter_count;
    if (definition >= function->instruction_count ||
        function->instructions[definition].type == XR_XIR_UNIT ||
        op_rules[function->instructions[definition].op].terminal)
        return XR_XIR_BAD_VALUE;
    if (function->instructions[definition].type != expected)
        return XR_XIR_BAD_TYPE;
    uint32_t from = graph->owner[definition], to = graph->owner[instruction];
    if (function->instructions[definition].op == XR_XIR_PROTECTED_SLOT_REF &&
        (from != to || instruction != definition + 1 || function->instructions[instruction].op != XR_XIR_CALL_INDIRECT))
        return XR_XIR_BAD_VALUE;
    if (from == to)
        return definition < instruction ? XR_XIR_OK : XR_XIR_BAD_DOMINANCE;
    uint64_t bits = graph->dominators[(size_t) to * graph->words + from / 64];
    return (bits & (UINT64_C(1) << (from % 64))) ? XR_XIR_OK : XR_XIR_BAD_DOMINANCE;
}

static bool local_access(XrXirOp op) {
    return op == XR_XIR_CELL_LOCAL_WRITE || op == XR_XIR_LOCAL_READ || op == XR_XIR_LOCAL_WRITE ||
        op == XR_XIR_SCALAR_LOCAL_READ || op == XR_XIR_SCALAR_LOCAL_WRITE ||
        op == XR_XIR_OWNED_LOCAL_READ || op == XR_XIR_OWNED_LOCAL_WRITE;
}
static bool local_write(XrXirOp op) {
    return op == XR_XIR_CELL_LOCAL_WRITE || op == XR_XIR_LOCAL_WRITE || op == XR_XIR_SCALAR_LOCAL_WRITE || op == XR_XIR_OWNED_LOCAL_WRITE;
}
static XrXirStatus local_operand(const XrXirTypes *types, const XrXirFunction *function, const XrXirInstruction *op,
                                  uint32_t id, uint32_t operand) {
    XrXirPlaceKind place = xr_xir_place_kind(function, id);
    bool local = operand == 0 && local_access(op->op);
    if (local ? place != XR_XIR_PLACE_LOCAL : place != XR_XIR_PLACE_NONE) return XR_XIR_BAD_VALUE;
    if (local) {
        XrXirType type = function->instructions[id - function->parameter_count].type;
        if ((op->op == XR_XIR_CELL_LOCAL_WRITE && !xr_xir_type_is_cell(types, type)) ||
            (op->op == XR_XIR_SCALAR_LOCAL_WRITE && !scalar(type)) ||
            (op->op == XR_XIR_OWNED_LOCAL_WRITE && !xr_xir_type_is_owned(types, type))) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

static XrXirStatus phi_uses(const Graph *graph, const XrXirFunction *function,
                           VerifyContext *context, uint32_t index) {
    const XrXirInstruction *op = &function->instructions[index];
    uint32_t block = graph->owner[index], predecessors = 0, previous = UINT32_MAX;
    for (uint32_t edge = graph->head[block]; edge != UINT32_MAX; edge = graph->next[edge]) {

        uint32_t from = graph->predecessor[edge];
        if (from != previous) ++predecessors;
        previous = from;
    }
    if (op->args[1] / 2 != predecessors) return XR_XIR_BAD_STRUCTURE;
    previous = UINT32_MAX;
    for (uint32_t a = 0; a < op->args[1]; a += 2) {

        uint32_t from = function->operands[op->args[0] + a];
        uint32_t value = function->operands[op->args[0] + a + 1];
        if (from >= function->block_count || (a && from <= previous)) return XR_XIR_BAD_STRUCTURE;
        previous = from;
        const XrXirInstruction *end = terminator(function, from);
        bool connected = false;
        for (uint32_t e = 0; e < op_rules[end->op].edges; ++e)
            if (end->targets[e] == block) connected = true;
        if (!connected) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = local_operand(context->module->types, function, op, value, 0);
        if (status == XR_XIR_OK) status = value_use(function, graph,
            function->blocks[from].first + function->blocks[from].count - 1, value, op->type);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus place_write_authority(const XrXirFunction *function,
    VerifyContext *context, uint32_t id) {
    for (;;) {

        XrXirPlaceKind place = xr_xir_place_kind(function, id);
        if (place == XR_XIR_PLACE_NONE) return XR_XIR_BAD_VALUE;
        const XrXirInstruction *op = &function->instructions[id - function->parameter_count];
        if (place == XR_XIR_PLACE_FIELD) {
            XrXirType type = xr_xir_operand_type(function, op->args[0]);
            const XrXirTypeNode *node = xr_xir_type_node(context->module->types, type);
            if (!node || (!xr_xir_type_is_struct(context->module->types, type) && !xr_xir_type_is_class(context->module->types, type)) ||
                op->immediate < 0 || (uint64_t)op->immediate > UINT32_MAX) return XR_XIR_BAD_TYPE;
            XrXirStatus status = xir_nominal_result_access(&context->remaining, context->module, context->location.function, type, (uint32_t)op->immediate, XR_XIR_NOMINAL_WRITE, &context->result_access);
            if (status != XR_XIR_OK) return status;
        } else if (place == XR_XIR_PLACE_SLOT) {
            const XrXirDeclarations *d = context->module->declarations;
            if (!d || op->immediate < 0 || (uint64_t)op->immediate >= d->slot_count) return XR_XIR_BAD_STRUCTURE;
            const XrXirSlot *slot = &d->slots[op->immediate];
            return slot->mutable ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
        } else if (place != XR_XIR_PLACE_INDEX) return XR_XIR_OK;
        id = op->args[0];
    }
}
static XrXirStatus role_operand(const XrXirFunction *function, const Graph *graph,
                                VerifyContext *context, uint32_t instruction,
                                uint32_t ordinal, XrXirType expected) {
    const XrXirInstruction *op = &function->instructions[instruction];
    uint32_t id = xr_xir_op_uses_operand_table(op->op) ?
        function->operands[op->args[0] + ordinal] : op->args[ordinal];
    XrXirPlaceKind place = xr_xir_place_kind(function, id);
    XrXirOperandRole role = xr_xir_operand_role(op->op, ordinal);
    /* An object place only starts a path; the identity itself cannot be assigned. */
    if ((role == XR_XIR_OPERAND_VALUE && place != XR_XIR_PLACE_NONE) ||
        (role == XR_XIR_OPERAND_WRITE && (place == XR_XIR_PLACE_NONE || place == XR_XIR_PLACE_OBJECT))) return XR_XIR_BAD_VALUE;
    if (role == XR_XIR_OPERAND_WRITE) {
        XrXirStatus status = place_write_authority(function, context, id);
        if (status != XR_XIR_OK) return status;
    }
    return value_use(function, graph, instruction, id, expected);
}

#include "xxir_hash_verify.inc.c"
#include "xxir_view_verify.inc.c"
#include "xxir_byte_array_verify.inc.c"

static XrXirStatus array_uses(const Graph *graph, const XrXirFunction *function,
                             VerifyContext *context, uint32_t instruction) {
    const XrXirInstruction *op = &function->instructions[instruction];
    if (op->op == XR_XIR_SLOT_PLACE) return XR_XIR_OK;
    const XrXirTypes *types = context->module->types;
    XrXirType array = op->type, cell = XR_XIR_UNIT;
    if (op->op == XR_XIR_CELL_PLACE) {
        cell = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_cell(types, cell) || xr_xir_cell_element(types, cell) != array)
            return XR_XIR_BAD_TYPE;
    } else if (op->op != XR_XIR_ARRAY_NEW && op->op != XR_XIR_ARRAY_REPEAT && op->op != XR_XIR_ARRAY_WITH_CAPACITY) {
        uint32_t receiver = op->op == XR_XIR_ARRAY_SET ? function->operands[op->args[0]] : op->args[0];
        array = xr_xir_operand_type(function, receiver);
        if (!xr_xir_type_is_array(types, array)) return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_CELL_PLACE && (xr_xir_type_is_nominal(types, array) ||
        xr_xir_type_is_map(types, array) || xr_xir_type_is_set(types, array)))
        return role_operand(function, graph, context, instruction, 0, cell);
    XrXirType element = xr_xir_array_element(types, array);
    XrXirStatus status = xir_effect_evidence_is_closed(context->module) || context->literal_type_names ?
        xr_xir_compile_type_constraints(&context->remaining, context->module, context->location.function, element, (XrXirConstraint){0}) :
        xr_xir_compile_type_satisfies(&context->remaining, context->module, context->location.function, element, (XrXirConstraint){0});
    if (status != XR_XIR_OK) return status;
    if (op->op == XR_XIR_ARRAY_GET && op->type != element) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_ARRAY_RESERVE && op->type != array) return XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_CLASS_ARRAY_SHIFT) {
        if (!xr_xir_type_is_nullable(types, op->type) || xr_xir_nullable_element(types, op->type) != element ||
            xr_xir_place_kind(function, op->args[0]) != XR_XIR_PLACE_FIELD) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *field = &function->instructions[op->args[0] - function->parameter_count];
        if (xr_xir_place_kind(function, field->args[0]) != XR_XIR_PLACE_OBJECT) return XR_XIR_BAD_TYPE;
    }
    uint32_t count = operand_count(function, op, context->module);

    for (uint32_t a = 0; a < count; ++a) {
        XrXirType expected = a ? element : array;
        if (op->op == XR_XIR_CELL_PLACE) expected = cell;
        if (op->op == XR_XIR_ARRAY_NEW) expected = element;
        if (op->op == XR_XIR_ARRAY_REPEAT) expected = a ? element : XR_XIR_I64;
        if (op->op == XR_XIR_ARRAY_WITH_CAPACITY || (op->op == XR_XIR_ARRAY_RESERVE && a == 1)) expected = XR_XIR_I64;
        if ((op->op == XR_XIR_ARRAY_GET || op->op == XR_XIR_ARRAY_SET) && a == 1) expected = XR_XIR_I64;
        status = role_operand(function, graph, context, instruction, a, expected);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus struct_uses(const Graph *graph, const XrXirFunction *function,
                              VerifyContext *context, uint32_t instruction) {
    const XrXirInstruction *op = &function->instructions[instruction];
    bool construct = op->op == XR_XIR_STRUCT_NEW, write = op->op == XR_XIR_STRUCT_SET;
    XrXirType type = construct ? op->type : xr_xir_operand_type(function, op->args[0]);
    const XrXirTypes *types = context->module->types;
    XrXirTypeDescription description = {0};
    XrXirStatus status = xr_xir_compile_type_description(&context->remaining, types, type, &description);
    if (status != XR_XIR_OK) return status;
    if (description.kind != XR_XIR_TYPE_NOMINAL || description.nominal_kind != XR_XIR_NOMINAL_STRUCT) return XR_XIR_BAD_TYPE;
    const XrXirNominalType *instance = description.instance;
    const XrXirNominalDeclaration *declaration = description.definition;
    uint32_t fields = description.field_count;
    if (construct ? op->args[1] != fields : op->immediate < 0 || (uint64_t) op->immediate >= fields)
        return XR_XIR_BAD_STRUCTURE;
    status = xir_nominal_result_access(&context->remaining, context->module, context->location.function, type, construct ? 0 : (uint32_t) op->immediate, construct ? XR_XIR_NOMINAL_CONSTRUCT : write ? XR_XIR_NOMINAL_WRITE : XR_XIR_NOMINAL_READ, &context->result_access);
    if (status != XR_XIR_OK) return status;
    if (write) {
        status = role_operand(function, graph, context, instruction, 0, type);
        if (status != XR_XIR_OK) return status;
    }
    uint32_t count = construct ? fields : 1;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t field = construct ? i : (uint32_t) op->immediate;
        uint32_t value = construct ? function->operands[op->args[0] + i] : op->args[write ? 1 : 0];
        XrXirType actual = construct || write ? xr_xir_operand_type(function, value) : op->type;
        XrXirFieldDescription member = {0};
        status = xr_xir_compile_description_field(&context->remaining, &description, field, &member);
        if (status == XR_XIR_OK && declaration) status = xr_xir_compile_type_substitution_matches(
            &context->remaining, types, instance->arguments, instance->argument_count, member.template_type, actual);
        else if (status == XR_XIR_OK) status = member.type == actual ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        if (status == XR_XIR_OK) status = local_operand(types, function, op, value, write ? 1 : i);
        if (status == XR_XIR_OK) status = value_use(function, graph, instruction, value, construct || write ? actual : type);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

static XrXirStatus class_uses(const Graph *graph, const XrXirFunction *function,
                              VerifyContext *context, uint32_t instruction) {
    const XrXirInstruction *op = &function->instructions[instruction];
    bool construct = op->op == XR_XIR_CLASS_NEW, write = op->op == XR_XIR_CLASS_SET;
    XrXirType type = construct ? op->type : xr_xir_operand_type(function, op->args[0]);
    const XrXirTypes *types = context->module->types;
    XrXirTypeDescription description = {0};
    XrXirStatus status = xr_xir_compile_type_description(&context->remaining, types, type, &description);
    if (status != XR_XIR_OK) return status;
    if (description.kind != XR_XIR_TYPE_NOMINAL || description.nominal_kind != XR_XIR_NOMINAL_CLASS) return XR_XIR_BAD_TYPE;
    const XrXirNominalType *instance = description.instance;
    const XrXirNominalDeclaration *declaration = description.definition;
    uint32_t fields = description.field_count;
    if (construct ? op->args[1] != fields : op->immediate < 0 || (uint64_t) op->immediate >= fields)
        return XR_XIR_BAD_STRUCTURE;
    status = xir_nominal_result_access(&context->remaining, context->module, context->location.function, type, construct ? 0 : (uint32_t) op->immediate, construct ? XR_XIR_NOMINAL_CONSTRUCT : write ? XR_XIR_NOMINAL_WRITE : XR_XIR_NOMINAL_READ, &context->result_access);
    if (status != XR_XIR_OK) return status;
    if (!construct) {
        status = local_operand(types, function, op, op->args[0], 0);
        if (status == XR_XIR_OK) status = value_use(function, graph, instruction, op->args[0], type);
        if (status != XR_XIR_OK) return status;
    }
    uint32_t count = construct ? fields : 1;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t field = construct ? i : (uint32_t) op->immediate;
        uint32_t value = construct ? function->operands[op->args[0] + i] : op->args[write ? 1 : 0];
        XrXirType actual = construct || write ? xr_xir_operand_type(function, value) : op->type;
        XrXirFieldDescription member = {0};
        status = xr_xir_compile_description_field(&context->remaining, &description, field, &member);
        if (status == XR_XIR_OK && declaration) status = xr_xir_compile_type_substitution_matches(
            &context->remaining, types, instance->arguments, instance->argument_count, member.template_type, actual);
        else if (status == XR_XIR_OK) status = member.type == actual ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        if (status == XR_XIR_OK) {
            XrXirProofContext proof={context->module,{XR_XIR_CONTEXT_FUNCTION,context->location.function,0}};
            status=xr_xir_compile_type_storage_prove(&context->remaining, &proof, actual);
        }
        if (status == XR_XIR_OK) status = local_operand(types, function, op, value, write ? 1 : i);
        if (status == XR_XIR_OK) status = value_use(function, graph, instruction, value, construct || write ? actual : type);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

#include "xxir_path_verify.inc.c"
#include "xxir_enum_verify.inc.c"

#include "xxir_invoke_verify.inc.c"
#include "xxir_error_verify.inc.c"
#include "xxir_panic_verify.inc.c"
#include "xxir_tuple_verify.inc.c"
#include "xxir_fixed_array_verify.inc.c"
#include "xxir_atomic_verify.inc.c"

#include "xxir_channel_verify.inc.c"
/* Binding admission checks the exact actual; cold transport adds no execution. */
static bool callable_binding_operation(XrXirOp op) {
    return op==XR_XIR_CALL || op==XR_XIR_INVOKE || op==XR_XIR_GENERATOR_NEW ||
        op==XR_XIR_FUNCTION_REF || op==XR_XIR_CLEANUP_REGISTER;
}

static XrXirStatus graph_specialized_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t i,bool *handled) {
    if (function->instructions[i].op>=XR_XIR_PTR_NULL && function->instructions[i].op<=XR_XIR_PTR_EQ) {
        const XrXirInstruction *op=&function->instructions[i];const XrXirTypes *types=context->module->types;
        *handled=true;
        if (op->op==XR_XIR_PTR_NULL) return xr_xir_type_is_pointer(types,op->type)?XR_XIR_OK:XR_XIR_BAD_TYPE;
        uint32_t count=op->op==XR_XIR_PTR_READONLY?1u:
            (op->op==XR_XIR_PTR_STORE || op->op==XR_XIR_PTR_COPY)?3u:2u;
        const uint32_t *ids=xr_xir_op_uses_operand_table(op->op)?function->operands+op->args[0]:op->args;
        XrXirType pointer=xr_xir_operand_type(function,ids[0]);
        if (!xr_xir_type_is_pointer(types,pointer)) return XR_XIR_BAD_TYPE;
        if ((op->op==XR_XIR_PTR_STORE || op->op==XR_XIR_PTR_COPY) && !xr_xir_pointer_writable(types,pointer))
            return XR_XIR_BAD_TYPE;
        if (op->op==XR_XIR_PTR_READONLY && (!xr_xir_type_is_pointer(types,op->type) ||
            xr_xir_pointer_writable(types,op->type))) return XR_XIR_BAD_TYPE;
        if (op->op==XR_XIR_PTR_OFFSET && op->type!=pointer) return XR_XIR_BAD_TYPE;
        if (op->op==XR_XIR_PTR_LOAD && op->type!=XR_XIR_U8) return XR_XIR_BAD_TYPE;
        for (uint32_t p=0;p<count;++p) {
            XrXirType expected=p?XR_XIR_I64:pointer;
            if ((op->op==XR_XIR_PTR_EQ || op->op==XR_XIR_PTR_COPY) && p==1) {
                expected=xr_xir_operand_type(function,ids[p]);
                if (!xr_xir_type_is_pointer(types,expected)) return XR_XIR_BAD_TYPE;
            }
            if (op->op==XR_XIR_PTR_STORE && p==2) expected=XR_XIR_U8;
            XrXirStatus status=role_operand(function,graph,context,i,p,expected);
            if (status!=XR_XIR_OK) return status;
        }
        return XR_XIR_OK;
    }
    if (function->instructions[i].op==XR_XIR_CHANNEL_SELECT) {
        *handled=true;return channel_select_uses(graph,function,context,i);
    }
    if (xr_xir_op_is_channel(function->instructions[i].op)) {
        *handled=true;return channel_uses(graph,function,context,i);
    }
    const XrXirInstruction *op=&function->instructions[i];*handled=true;
    if(op->op==XR_XIR_SLOT_GROUP_INIT) {
        uint64_t packed=(uint64_t)op->immediate;
        uint32_t first=(uint32_t)(packed>>32),count=(uint32_t)packed,payload=0;

        for(uint32_t field=0;field<count;++field) {
            XrXirType type=context->module->declarations->slots[first+field].type;
            if(type==XR_XIR_UNIT)continue;
            XrXirStatus status=type_use_context(context,context->location.function,type);
            if(status==XR_XIR_OK)status=role_operand(function,graph,context,i,payload++,type);
            if(status!=XR_XIR_OK)return status;
        }
        if(payload!=op->args[1])return XR_XIR_BAD_STRUCTURE;
        return XR_XIR_OK;
    }
    if (xr_xir_op_is_atomic(op->op)) {
        XrXirStatus status = atomic_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op == XR_XIR_TUPLE_NEW || op->op == XR_XIR_TUPLE_FIELD) {
        XrXirStatus status=tuple_uses(graph,function,context,i);
        if (status!=XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if((op->op>=XR_XIR_FIXED_ARRAY_NEW && op->op<=XR_XIR_FIXED_ARRAY_LEN) || op->op==XR_XIR_FIXED_ARRAY_UPDATE)
        return fixed_array_uses(graph,function,context,i);
    if ((op->op >= XR_XIR_FIELD_PLACE && op->op <= XR_XIR_PLACE_WRITE) || op->op == XR_XIR_CELL_PROJECT) {
        XrXirStatus status = path_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op == XR_XIR_OBJECT_PLACE) {
        XrXirType object = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_class(context->module->types, object) || op->type != object) return XR_XIR_BAD_TYPE;
        XrXirStatus status = role_operand(function, graph, context, i, 0, object);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW) {
        XrXirStatus status = error_filter_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op >= XR_XIR_ENUM_NEW && op->op <= XR_XIR_ENUM_GET) {
        XrXirStatus status = enum_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op >= XR_XIR_CLASS_NEW && op->op <= XR_XIR_CLASS_SET) {
        XrXirStatus status = class_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op >= XR_XIR_STRUCT_NEW && op->op <= XR_XIR_STRUCT_SET) {
        XrXirStatus status = struct_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if ((op->op >= XR_XIR_VIEW_NEW && op->op <= XR_XIR_VIEW_CLEANUP) || op->op == XR_XIR_VIEW_MOVE) {
        XrXirStatus status=view_uses(graph,function,context,i);
        if (status!=XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op >= XR_XIR_MAP_NEW && op->op <= XR_XIR_MAP_VALUE_AT) {
        XrXirStatus status = hash_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op==XR_XIR_BYTE_ARRAY_APPEND || op->op==XR_XIR_BYTE_ARRAY_REPEAT)
        return byte_array_uses(graph,function,context,i);
    if ((op->op >= XR_XIR_CELL_PLACE && op->op <= XR_XIR_ARRAY_LEN) || op->op == XR_XIR_ARRAY_REPEAT ||
        op->op == XR_XIR_CLASS_ARRAY_SHIFT || (op->op >= XR_XIR_ARRAY_CAPACITY && op->op <= XR_XIR_ARRAY_RESERVE)) {
        XrXirStatus status = array_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    if (op->op == XR_XIR_PHI) {
        XrXirStatus status = phi_uses(graph, function, context, i);
        if (status != XR_XIR_OK) return status;
        return XR_XIR_OK;
    }
    *handled=false;return XR_XIR_OK;
}

#include "xxir_task_local_type.h"
#include "xxir_task_timeout_type.h"
static XrXirStatus graph_expected_type(const XrXirFunction *function,VerifyContext *context,
    uint32_t i,XrXirType *output) {
    const XrXirInstruction *op=&function->instructions[i];
    XrXirType expected = op->type;
    if(op->op==XR_XIR_TASK_LOCAL_LOOKUP || op->op==XR_XIR_TASK_LOCAL_PUSH) {
        expected=xr_xir_operand_type(function,op->args[0]);
        if(!xir_task_local_key_type(context->module->types,expected) ||
            (op->op==XR_XIR_TASK_LOCAL_LOOKUP && op->type!=expected) ||
            (op->op==XR_XIR_TASK_LOCAL_PUSH && xr_xir_operand_type(function,op->args[1])!=expected)) return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_CONTEXT_SPREAD) {
        expected=xr_xir_operand_type(function,op->args[0]);
        if(!xir_context_type(context->module->types,expected)) return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_SCOPE_JOIN)expected=xr_xir_operand_type(function,op->args[0]);
    bool task_wait = op->op == XR_XIR_TASK_AWAIT || op->op == XR_XIR_TASK_TIMEOUT;
    if (task_wait || op->op == XR_XIR_ITERATOR_HAS_NEXT || op->op == XR_XIR_ITERATOR_NEXT ||
        op->op == XR_XIR_ITERATOR_NTH || op->op == XR_XIR_ITERATOR_CLOSE) {
        expected = xr_xir_operand_type(function, op->args[0]);
        const XrXirTypeNode *receiver = xr_xir_type_node(context->module->types, expected);
        if (!receiver || receiver->kind != (uint32_t)(task_wait ? XR_XIR_TYPE_TASK : XR_XIR_TYPE_ITERATOR) ||
            (task_wait && xr_xir_type_is_thread(context->module->types, expected)))
            return XR_XIR_BAD_TYPE;
        if (op->op == XR_XIR_TASK_TIMEOUT && (receiver->parameter_span ||
            !xir_task_timeout_error(context->module->types, receiver->result, op->type))) return XR_XIR_BAD_TYPE;
        if (task_wait && context->module->stage == XR_XIR_LOWERED &&
            !xr_xir_task_result_shape(context->module->types, receiver->element)) return XR_XIR_UNSUPPORTED;
    }
    if (op->op==XR_XIR_TASK_CANCEL || op->op==XR_XIR_TASK_POLL || op->op==XR_XIR_TASK_AWAIT_RESULT) {
        expected=xr_xir_operand_type(function,op->args[0]);
        const XrXirTypeNode *task=xr_xir_type_node(context->module->types,expected);
        if (!task || task->kind!=XR_XIR_TYPE_TASK || xr_xir_type_is_thread(context->module->types,expected))
            return XR_XIR_BAD_TYPE;
        if (op->op==XR_XIR_TASK_POLL) {
            if (!xr_xir_type_is_nullable(context->module->types,op->type) ||
                !xr_xir_task_result_matches_task(context->module->types,
                    xr_xir_nullable_element(context->module->types,op->type),expected)) return XR_XIR_BAD_TYPE;
        }
    }
    if (op->op==XR_XIR_THREAD_JOIN || op->op==XR_XIR_THREAD_DONE) {
        expected=xr_xir_operand_type(function,op->args[0]);
        if (!xr_xir_type_is_thread(context->module->types,expected) ||
            (op->op==XR_XIR_THREAD_JOIN && op->type!=xr_xir_task_element(context->module->types,expected)))
            return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_JSON_DECODE_SCALAR || xr_xir_op_json_materialized_decode(op->op) ||
        op->op == XR_XIR_JSON_PARSE_WITH_REST) {
        bool rest = op->op == XR_XIR_JSON_PARSE_WITH_REST;
        XrXirType target = rest ? xir_json_with_rest_payload(context->module->types, op->type) :
            xr_xir_nullable_element(context->module->types, op->type);
        if (!xr_xir_type_is_parameter(target) ||
            !context->module->generics) return XR_XIR_BAD_TYPE;
        const XrXirGeneric *generic = &context->module->generics[context->location.function];
        uint32_t parameter = (uint32_t)target - XR_XIR_TYPE_PARAMETER_BASE;
        if (parameter >= generic->parameter_count || xr_xir_binder_kind(generic, parameter) != XR_XIR_BINDER_TYPE ||
            !generic->constraints || !(generic->constraints[parameter].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE))
            return XR_XIR_BAD_TYPE;
        if (op->op == XR_XIR_JSON_DECODE_OBJECT) {
            expected = xr_xir_operand_type(function, function->operands[op->args[0]]);
            if (!xr_xir_json_object_type(context->module->types, expected)) return XR_XIR_BAD_TYPE;
        } else if (rest) {
            if (xir_json_rest_provider(context->module, context->location.function) == UINT32_MAX)
                return XR_XIR_BAD_TYPE;
            expected = XR_XIR_STRING;
        } else expected = XR_XIR_JSON_VALUE;
    }
    if(op->op==XR_XIR_JSON_NULL && op->type!=XR_XIR_JSON_VALUE)return XR_XIR_BAD_TYPE;
    if(op->op==XR_XIR_JSON_VALUE_INJECT) {
        expected=xr_xir_operand_type(function,op->args[0]);
        if (op->type != XR_XIR_JSON_VALUE && !xr_xir_json_object_type(context->module->types, op->type))
            return XR_XIR_BAD_TYPE;
        uint32_t id = (uint32_t)expected;
        XrXirStatus status = id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT ?
            xr_xir_compile_json_encoding_bound(&context->remaining, context->module, context->location.function, expected) :
            xir_json_encoding_closed(&context->remaining, context->module->types, expected, op->type, context->control);
        if (status == XR_XIR_UNSUPPORTED) return XR_XIR_BAD_TYPE;
        if (status != XR_XIR_OK) return status;
    }
    if(op->op==XR_XIR_DATA_UNION_INJECT) {
        expected=xr_xir_operand_type(function,op->args[0]);
        if(!xr_xir_data_union_contains(context->module->types,op->type,expected))return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_DATA_UNION_IS) {
        /* A synthesized enum tests its variant tag; a Class-only union reads the
         * handle's nominal identity. Both name one exact member. */
        expected=xr_xir_operand_type(function,op->args[0]);
        XrXirType target=(XrXirType)op->immediate;
        if(!xr_xir_data_union_contains(context->module->types,expected,target))return XR_XIR_BAD_TYPE;
    }
    if(op->op==XR_XIR_DATA_UNION_GET) {
        /* The result names one exact member of the operand's union. */
        expected=xr_xir_operand_type(function,op->args[0]);
        if(!xr_xir_data_union_contains(context->module->types,expected,op->type))return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_NULLABLE_SOME)
        expected = xr_xir_nullable_element(context->module->types, op->type);
    if (op->op == XR_XIR_I64_TRY_PARSE || op->op == XR_XIR_F64_TRY_PARSE ||
        op->op == XR_XIR_BOOL_TRY_PARSE) expected = XR_XIR_STRING;
    if (op->op == XR_XIR_EQUAL) {
        expected = xr_xir_operand_type(function,op->args[0]);
        XrXirStatus status = xr_xir_compile_type_constraints(&context->remaining, context->module, context->location.function, expected, (XrXirConstraint){.markers = XR_XIR_CONSTRAINT_EQUAL});
        if (status != XR_XIR_OK) return status;
    }
    if(op->op==XR_XIR_COPY || op->op==XR_XIR_OWNED_RETAIN) {
        XrXirType actual=xr_xir_operand_type(function,op->args[0]);
        if(actual!=op->type && xr_xir_class_is_subtype(context->module->types,actual,op->type)) {
            if(op->args[0]>=function->parameter_count) {
                XrXirOp source=function->instructions[op->args[0]-function->parameter_count].op;
                if(source==XR_XIR_CELL_TAKE || source==XR_XIR_VALUE_TAKE)return XR_XIR_UNSUPPORTED;
            }
            expected=actual;
        }
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN) {
        expected = xr_xir_operand_type(function, op->args[0]);
        XrXirStatus status = xr_xir_compile_callable_weakening(&context->remaining, context->module->types, expected, op->type);
        if (status != XR_XIR_OK) return status;
    }
    if (op->op==XR_XIR_GENERATOR_YIELD)
        expected=xr_xir_iterator_element(context->module->types,function->result);
    else if (op->op == XR_XIR_RETURN)
        expected = xr_xir_function_completion(context->module,context->location.function);
    else if (op->op == XR_XIR_BRANCH)
        expected = XR_XIR_BOOL;
    else if (op->op == XR_XIR_EQ_INT || op->op == XR_XIR_LT_INT ||
             (op->op >= XR_XIR_NE_INT && op->op <= XR_XIR_GE_INT)) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_integer(expected)) return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_CONVERT_NUMBER || (op->op >= XR_XIR_EQ_FLOAT && op->op <= XR_XIR_GE_FLOAT)) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (op->op == XR_XIR_CONVERT_NUMBER ? !xr_xir_type_is_number(expected) : !xr_xir_float_bits(expected))
            return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_THROW || op->op == XR_XIR_CLEANUP_ERROR || op->op == XR_XIR_ERROR_ERASE || op->op == XR_XIR_PANIC_ERROR) {
        if (op->op == XR_XIR_ERROR_ERASE && op->type != XR_XIR_ERROR) return XR_XIR_BAD_TYPE;
        expected = xr_xir_operand_type(function, op->args[0]);
        if (op->op==XR_XIR_PANIC_ERROR && expected!=XR_XIR_ERROR) return XR_XIR_BAD_TYPE;
        XrXirStatus status = xr_xir_compile_type_constraints(&context->remaining, context->module, context->location.function, expected, (XrXirConstraint){.markers = XR_XIR_CONSTRAINT_ERROR});
        if (status != XR_XIR_OK) return status;
    }
    if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_STORE)
        expected = context->module->declarations->slots[op->immediate].type;
    if (op->op == XR_XIR_TIMER_AFTER_MS || op->op == XR_XIR_RANGE_CHECK || op->op == XR_XIR_INDEX_CHECK) expected = XR_XIR_I64;
    if (op->op == XR_XIR_NULLABLE_IS_SOME || op->op == XR_XIR_NULLABLE_UNWRAP) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_nullable(context->module->types, expected) ||
            (op->op == XR_XIR_NULLABLE_UNWRAP && xr_xir_nullable_element(context->module->types, expected) != op->type))
            return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_PROTECTED_SLOT_NEW || op->op == XR_XIR_PROTECTED_SLOT_READ || op->op == XR_XIR_PROTECTED_SLOT_REF) {
        expected = xr_xir_operand_type(function, op->args[0]);
        XrXirType payload = op->op == XR_XIR_PROTECTED_SLOT_NEW ? expected : op->type;
        if (op->op == XR_XIR_PROTECTED_SLOT_REF) payload = xr_xir_cell_element(context->module->types, payload);
        XrXirStatus status = xr_xir_compile_type_constraints(&context->remaining, context->module,
            context->location.function, payload, (XrXirConstraint){.markers=XR_XIR_CONSTRAINT_SENDABLE});
        if (status != XR_XIR_OK) return status;
    }
    if (op->op == XR_XIR_RUNE_TO_INTEGER) {
        if (op->type != XR_XIR_I64 && op->type != XR_XIR_U32) return XR_XIR_BAD_TYPE;
        expected = XR_XIR_RUNE;
    }
    if (op->op == XR_XIR_RUNE_IS_WHITESPACE || op->op == XR_XIR_RUNE_IS_LETTER ||
        op->op == XR_XIR_RUNE_IS_NUMBER || op->op == XR_XIR_RUNE_IS_ALPHANUMERIC) expected = XR_XIR_RUNE;
    if (op->op==XR_XIR_STRING_COPY_BYTES || op->op==XR_XIR_STRING_REPLACE || op->op==XR_XIR_STRING_RUNES) expected=XR_XIR_STRING;
    if (op->op == XR_XIR_INTEGER_TO_RUNE) expected = XR_XIR_I64;
    if (op->op == XR_XIR_TO_STRING) {
        expected = xr_xir_operand_type(function, op->args[0]);
        XrXirStatus display=xir_display_type(&context->remaining,context->module->types,expected,NULL);
        if (display!=XR_XIR_OK) return display;
    }
    if (op->op == XR_XIR_CELL_NEW || op->op==XR_XIR_CELL_NEW_TAKE) expected = xr_xir_cell_element(context->module->types, op->type);
    if (op->op == XR_XIR_CELL_READ || op->op==XR_XIR_CELL_TAKE) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_cell(context->module->types, expected) ||
            xr_xir_cell_element(context->module->types, expected) != op->type) return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_CELL_WRITE || op->op==XR_XIR_CELL_WRITE_TAKE) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_cell(context->module->types, expected)) return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_CELL_STRING_APPEND) {
        expected = xr_xir_operand_type(function, op->args[0]);
        if (!xr_xir_type_is_cell(context->module->types, expected) ||
            xr_xir_cell_element(context->module->types, expected) != XR_XIR_STRING)
            return XR_XIR_BAD_TYPE;
    }
    if (op->op == XR_XIR_WRITE_STREAM || op->op == XR_XIR_STRING_LEN ||
        op->op == XR_XIR_EQ_STRING || op->op == XR_XIR_NE_STRING ||
        (op->op >= XR_XIR_LT_STRING && op->op <= XR_XIR_GE_STRING) ||
        op->op == XR_XIR_STRING_INDEX_OF ||
        op->op == XR_XIR_STRING_LAST_INDEX_OF) expected = XR_XIR_STRING;

    if (op->op == XR_XIR_PANIC_CODE || op->op == XR_XIR_PANIC_MESSAGE || op->op==XR_XIR_PANIC_REPLACED_ERROR) expected = XR_XIR_PANIC_INFO;
    *output=expected;return XR_XIR_OK;
}

static XrXirStatus graph_uses(const Graph *graph, const XrXirFunction *function,
                            VerifyContext *context) {
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        context->location.block = graph->owner[i];
        context->location.instruction = i;

        const XrXirInstruction *op = &function->instructions[i];
        bool handled=false;
        XrXirStatus specialized=graph_specialized_uses(graph,function,context,i,&handled);
        if (specialized!=XR_XIR_OK) return specialized;
        if (handled) continue;
        XrXirType expected;
        XrXirStatus typed=graph_expected_type(function,context,i,&expected);
        if (typed!=XR_XIR_OK) return typed;
        if (local_write(op->op)) {
            if (op->args[0] < function->parameter_count ||
                op->args[0] - function->parameter_count >= function->instruction_count) return XR_XIR_BAD_VALUE;
            expected = function->instructions[op->args[0] - function->parameter_count].type;
        }
        const XrXirTypeNode *indirect = NULL;
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
            uint32_t callee = (uint32_t) op->immediate;
            XrXirType type = xr_xir_operand_type(function, callee);
            indirect = xr_xir_callable_signature(context->module->types, type);
            XrXirStatus status = local_operand(context->module->types, function, op, callee, 0);
            if (status == XR_XIR_OK) status = value_use(function, graph, i, callee, type);
            if (status != XR_XIR_OK) return status;
        }
        uint32_t count = operand_count(function, op, context->module);

        for (uint32_t a = 0; a < count; ++a) {
            XrXirType operand_type = indirect ? indirect->parameters[a].type : expected;
            if (op->op == XR_XIR_CALL_INTRINSIC &&
                !xr_xir_intrinsic_parameter(xr_xir_intrinsic(op->immediate), a, &operand_type))
                return XR_XIR_BAD_TYPE;
            if (op->op == XR_XIR_CALL_REQUIREMENT)
                operand_type = xr_xir_operand_type(function, function->operands[op->args[0] + a]);
            if(op->op==XR_XIR_CLASS_METHOD_REF)operand_type=xr_xir_operand_type(function,op->args[0]);
            if (xr_xir_op_references_function(op->op)) {
                uint32_t operand = function->operands[op->args[0] + a];
                if (operand >= (uint64_t) function->parameter_count + function->instruction_count) return XR_XIR_BAD_VALUE;
                operand_type = xr_xir_operand_type(function, operand);
                uint32_t prefix=xr_xir_op_is_scoped_spawn(op->op)?1u:0u;
                XrXirStatus match = a<prefix ? XR_XIR_OK : xr_xir_compile_call_type_matches(&context->remaining, context->module, context->location.function, op, context->module->functions[op->immediate].parameters[a-prefix], operand_type);
                if (match == XR_XIR_BAD_TYPE && callable_binding_operation(op->op))
                    match = xir_effect_call_binding_candidate(&context->remaining,context->module,
                        context->location.function,i,a);
                if (match != XR_XIR_OK) return match;
            } else if(indirect) {
                uint32_t operand=function->operands[op->args[0]+a];
                XrXirType actual=xr_xir_operand_type(function,operand);
                if(actual!=operand_type) {
                    XrXirStatus match=XR_XIR_OK;
                    if(!context->indirect_bindings.module)
                        match=xir_effect_indirect_bindings_open(&context->remaining,context->module,&context->indirect_bindings);
                    if(match==XR_XIR_OK)match=xir_effect_indirect_binding_candidate(&context->remaining,
                        &context->indirect_bindings,context->location.function,i,a);
                    if(match!=XR_XIR_OK) return match;
                    operand_type=actual;
                }
            }
            if ((op->op == XR_XIR_SHL_INT || op->op == XR_XIR_SHR_INT) && a == 1) {
                operand_type = xr_xir_operand_type(function, op->args[1]);
                if (!xr_xir_type_is_integer(operand_type)) return XR_XIR_BAD_TYPE;
            }
            if ((op->op == XR_XIR_STRING_INDEX_OF && a == 2) ||
                ((op->op == XR_XIR_ITERATOR_NTH || op->op == XR_XIR_TASK_TIMEOUT) && a == 1)) operand_type = XR_XIR_I64;
            if (op->op == XR_XIR_INVOKE_JSON_PARSE) {
                if (a >= function->parameter_count) return XR_XIR_BAD_STRUCTURE;
                operand_type = function->parameters[a];
            }
            if ((xr_xir_op_json_materialized_decode(op->op) || op->op == XR_XIR_JSON_PARSE_WITH_REST) && a == 1) {
                XrXirStatus status = xir_json_decode_policy(context->module, context->construction,
                    context->location.function, &operand_type);
                if (status != XR_XIR_OK) return status;
            }
            if (op->op == XR_XIR_ASSERT_CONDITION) operand_type = a ? XR_XIR_STRING : XR_XIR_BOOL;
            if ((op->op == XR_XIR_CELL_WRITE || op->op==XR_XIR_CELL_WRITE_TAKE || op->op == XR_XIR_CELL_LOCAL_WRITE) && a == 1) operand_type = xr_xir_cell_element(context->module->types, expected);
            if (op->op == XR_XIR_CELL_STRING_APPEND && a == 1) {
                operand_type = XR_XIR_STRING;
                if (op->immediate) {
                    operand_type = xr_xir_operand_type(function, op->args[1]);
                    if (operand_type != XR_XIR_BOOL && operand_type != XR_XIR_RUNE &&
                        !xr_xir_type_is_number(operand_type)) return XR_XIR_BAD_TYPE;
                }
            }
            if (op->op == XR_XIR_OUTPUT || op->op == XR_XIR_PRINT) {
                uint32_t id = op->op == XR_XIR_PRINT ? function->operands[op->args[0] + a] : op->args[a];
                if (id >= function->parameter_count + function->instruction_count) return XR_XIR_BAD_VALUE;
                operand_type = id < function->parameter_count ? function->parameters[id] :
                    function->instructions[id - function->parameter_count].type;
                if (operand_type == XR_XIR_UNIT) return XR_XIR_BAD_VALUE;
                if (operand_type != XR_XIR_BOOL && operand_type != XR_XIR_RUNE && !xr_xir_type_is_number(operand_type) && operand_type != XR_XIR_STRING) return XR_XIR_BAD_TYPE;
            }
            uint32_t id = xr_xir_op_references_function(op->op) || op->op == XR_XIR_CALL_INTRINSIC ||
                op->op == XR_XIR_CALL_REQUIREMENT || op->op == XR_XIR_CALL_INDIRECT ||
                op->op == XR_XIR_INVOKE_INDIRECT || op->op == XR_XIR_INVOKE_JSON_PARSE ||
                op->op == XR_XIR_JSON_DECODE_SCALAR || xr_xir_op_json_materialized_decode(op->op) ||
                op->op == XR_XIR_JSON_PARSE_WITH_REST ||
                op->op == XR_XIR_PRINT || op->op == XR_XIR_STRING_INDEX_OF ||
                op->op == XR_XIR_STRING_REPLACE || op->op == XR_XIR_BYTE_ARRAY_REPEAT || op->op == XR_XIR_RANGE_CHECK ?
                function->operands[op->args[0] + a] : op->args[a];
            XrXirStatus status = local_operand(context->module->types, function, op, id, a);
            if (status == XR_XIR_OK) status = value_use(function, graph, i, id, operand_type);
            if (status != XR_XIR_OK)
                return status;
        }
    }
    return XR_XIR_OK;
}

#include "xxir_initialization.inc.c"
#include "xxir_move_flow.inc.c"
#include "xxir_cleanup_frontier.inc.c"
static XrXirStatus verify_function(const XrXirFunction *function, XrXirStage stage,
                                 VerifyContext *context, bool signature_constraints_proved) {
    XrXirStatus status = function_shape(function, stage, context, signature_constraints_proved);
    if (status != XR_XIR_OK)
        return status;
    uint32_t index=(uint32_t)(function-context->module->functions);
    if (context->module->declarations) {
        const XrXirFunctionIdentity *identity = &context->module->declarations->functions[index];
        if (identity->native_callable || (identity->promises & XR_XIR_FUNCTION_PACKAGE_C)) return XR_XIR_OK;
    }
    Graph graph = {0};
    status = graph_allocate(&graph, function, context);
    if (status == XR_XIR_OK)
        status = graph_connect(&graph, function);
    if (status == XR_XIR_OK)
        status = graph_dominators(&graph, function);
    if (status == XR_XIR_OK)
        status = invoke_edges(&graph, function, context);
    if (status == XR_XIR_OK)
        status = panic_edges(&graph, function, context);
    if (status == XR_XIR_OK)
        status = cleanup_frontiers(&graph, function, context);
    if (status == XR_XIR_OK)
        status = graph_uses(&graph, function, context);
    if (status == XR_XIR_OK)
        status = task_scope_uses(&graph,function,context);
    if (status == XR_XIR_OK)
        status = move_check(function,context);
    if (status == XR_XIR_OK)
        status = initialization_check(function, NULL, context);
    return status;
}

#include "xxir_interface_access.inc.c"

static XrXirStatus verify_nominal_modules(const XrXirModule *module, XrXirCompileContext *remaining) {
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    if (!table) return XR_XIR_OK;
    if (!module->declarations) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < table->count; ++i) {
        const XrXirLiteral name = table->declarations ? table->declarations[i].module : table->identities[i].module;
        bool found = false;
        for (uint32_t m = 0; m < module->declarations->module_count; ++m) {
            const XrXirSourceModule *owner = &module->declarations->modules[m];

            if (owner->name_length == name.length && !memcmp(owner->name, name.bytes, name.length)) {
                const XrXirNominalNativeRecord *native = table->declarations ?
                    &table->declarations[i].native : &table->identities[i].native;
                if (native->native_id) {

                    const XrXirFunction *initializer = &module->functions[owner->initializer];
                    if (initializer->parameter_count || initializer->result != XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
                }
                if (table->declarations) {
                    const XrXirNominalDeclaration *d = &table->declarations[i];
                    for (uint32_t f = 0; f < d->field_count; ++f) {
                        XrXirStatus status = xr_xir_compile_type_access(remaining, module, owner->initializer, d->fields[f].type);
                        if (status != XR_XIR_OK) return status;
                    }
                }
                found = true; break;
            }
        }
        if (!found) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}

static XrXirStatus verify_provenance(const XrXirModule *module, const XrXirCompileContext *remaining,
    const XrXirEffects *source_effects,XrCompileRequestControl *control,XrXirDiagnostic *diagnostic) {
    const XrXirProvenance *p = module->provenance;
    XrXirStatus shape = xir_effect_contract_shape_verify(remaining, module);
    if (shape != XR_XIR_OK) return shape;
    if (p->kind == XR_XIR_EVIDENCE_TEMPLATE) return XR_XIR_OK;
    if (module->stage != XR_XIR_CHECKED && module->stage != XR_XIR_LOWERED) return XR_XIR_BAD_STAGE;
    if (p->source->module.stage != XR_XIR_CHECKED ||
        p->source->module.linkage_kind != XR_XIR_PROGRAM) return XR_XIR_BAD_STAGE;
    uint64_t bytes = sizeof(*p) + (uint64_t)p->count * sizeof(*p->origins);
    if (!(bytes <= SIZE_MAX)) return XR_XIR_BUDGET;
    for (uint32_t i = 0; i < p->count; ++i) {
        bytes = (uint64_t)p->origins[i].argument_count * sizeof(XrXirType);
        if (!(bytes <= SIZE_MAX)) return XR_XIR_BUDGET;
    }
    return xr_xir_compile_provenance_verify(remaining, module, p, source_effects,control,diagnostic);
}

static XrXirStatus verify_signature_structure(const XrXirModule *module, XrXirCompileContext *remaining) {
    XirTypeScratch scratch = {remaining->resources, NULL, 0};
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        if (!!function->parameters != !!function->parameter_count) { status = XR_XIR_BAD_STRUCTURE; break; }
        if (function->parameter_count > remaining->limits.parameters) { status = XR_XIR_BUDGET; break; }
        const XrXirParameterNames *names=xr_xir_parameter_names_find(module->declarations,
            XR_XIR_PARAMETER_FUNCTION,f,0);
        if(names && (names->parameter_offset>function->parameter_count ||
            names->count!=function->parameter_count-names->parameter_offset)) {
            status=XR_XIR_BAD_STRUCTURE;break;
        }
        if (module->declarations && (module->declarations->functions[f].promises & XR_XIR_FUNCTION_REST) &&
            (!function->parameter_count || !xr_xir_type_is_array(module->types,
                function->parameters[function->parameter_count-1]))) {status=XR_XIR_BAD_TYPE;break;}
        uint32_t count = module->generics ? module->generics[f].parameter_count : 0;
        status = xr_xir_compile_type_expression_shape_scratch(remaining, module->types, function->result, count, &scratch);
        for (uint32_t p = 0; p < function->parameter_count && status == XR_XIR_OK; ++p) {
            if (function->parameters[p] == XR_XIR_UNIT) { status = XR_XIR_BAD_TYPE; break; }
            status = xr_xir_compile_type_expression_shape_scratch(remaining, module->types, function->parameters[p], count, &scratch);
        }
        if (status != XR_XIR_OK) break;
    }
    xir_type_scratch_free(&scratch);
    return status;
}

#include "xxir_effect_obligations.inc.c"

static XrXirStatus verify_metadata_parameter_count(const XrXirModule *module, XrXirCompileContext *context) {
    uint32_t total;
    XrXirStatus status = xr_xir_compile_types_parameter_count(context, module->types, &total);
    if (status != XR_XIR_OK) return status;
    if (module->generics) for (uint32_t f = 0; f < module->function_count; ++f) {
        if (module->generics[f].parameter_count > context->limits.parameters - total) return XR_XIR_BUDGET;
        total += module->generics[f].parameter_count;
    }
    context->limits.parameters -= total;
    return XR_XIR_OK;
}

static XrXirStatus structure_verify_ordinary(VerifyContext *context,
    const XrXirConstruction *construction,const uint8_t *physical_scope) {
    const XrXirModule *module=context->module;
    XrXirStatus status = XR_XIR_OK;
    bool signature_constraints_proved = false;
    if (!module || !module->functions || !module->function_count)
        status = XR_XIR_BAD_STRUCTURE;
    else if (module->linkage_kind != XR_XIR_PROGRAM && module->linkage_kind != XR_XIR_LIBRARY)
        status = XR_XIR_BAD_STRUCTURE;
    else if (module->linkage_kind == XR_XIR_LIBRARY &&
             (module->stage == XR_XIR_LOWERED || xir_effect_evidence_is_closed(module)))
        status = XR_XIR_BAD_STAGE;
    else if (module->stage != XR_XIR_BUILT && module->stage != XR_XIR_CHECKED &&
             module->stage != XR_XIR_LOWERED)
        status = XR_XIR_BAD_STAGE;
    else if (!spend_count(&context->remaining.limits.functions, module->function_count))
        status = XR_XIR_BUDGET;
    if (status == XR_XIR_OK) {
        status = xr_xir_compile_types_structure_verify(&context->remaining, module->types);
        if(status==XR_XIR_OK)status=xir_compile_class_hierarchy_verify(&context->remaining,module->types,context->control);
        if (status == XR_XIR_OK && module->types && module->types->nominals) {
            bool identities = module->types->nominals->identities != NULL;
            if (identities != (module->stage == XR_XIR_LOWERED)) status = XR_XIR_BAD_STAGE;
        }
    }
    if (status == XR_XIR_OK) {
        if (module->types && module->types->interfaces && module->stage == XR_XIR_LOWERED) status = XR_XIR_BAD_STAGE;
        if (module->types && ((!module->generics && !module->types->nominals && !module->types->interfaces) || module->stage == XR_XIR_LOWERED))
            for (uint32_t t = 0; t < module->types->count; ++t)
                if (module->types->nodes[t].parameter_span) status = XR_XIR_BAD_TYPE;
    }
    if (status == XR_XIR_OK) {
        status = xir_module_declarations_verify(&context->remaining, module, context->control);
    }
    if (status == XR_XIR_OK) status = verify_nominal_modules(module, &context->remaining);
    if (status == XR_XIR_OK) status = xr_xir_compile_generics_structure_verify(&context->remaining, module);
    if (status == XR_XIR_OK) status = verify_metadata_parameter_count(module, &context->remaining);
    if (status == XR_XIR_OK) status = verify_signature_structure(module, &context->remaining);
    if(status==XR_XIR_OK)status=xir_compile_class_declarations_verify(module,&context->location,context->control);
    if (status == XR_XIR_OK) status = xir_hashable_witnesses_verify(&context->remaining,module,context->control);
    if (status == XR_XIR_OK) status = verify_interface_access(module, &context->remaining);
    if (status == XR_XIR_OK && module->stage == XR_XIR_LOWERED && module->declarations &&
        module->declarations->implementations) status = XR_XIR_BAD_STAGE;
    if (status == XR_XIR_OK) status = xr_xir_compile_implementations_verify(&context->remaining, module, NULL);
    if (status == XR_XIR_OK) status = xr_xir_compile_defaults_verify(&context->remaining, module);
    if (status == XR_XIR_OK) status = xir_construction_verify(&context->remaining, module, construction,NULL);
    if (status == XR_XIR_OK) status = xr_xir_compile_result_binders_verify(&context->remaining, module);
    if (status == XR_XIR_OK) {
        status = xr_xir_compile_module_constraints_verify(&context->remaining, module);
        if (status == XR_XIR_OK && (module->types || module->generics)) {
            signature_constraints_proved = true;
        }
    }
    if (status == XR_XIR_OK && module->declarations) {
        const XrXirDeclarations *d = module->declarations;
        if (module->linkage_kind == XR_XIR_PROGRAM) {
            const XrXirFunction *entry = &module->functions[d->entry_function];
            if (entry->parameter_count || entry->result != XR_XIR_I64 ||
                (module->generics && module->generics[d->entry_function].parameter_count)) status = XR_XIR_BAD_TYPE;
        }
        for (uint32_t m = 0; m < d->module_count && status == XR_XIR_OK; ++m) {
            const XrXirFunction *init = &module->functions[d->modules[m].initializer];
            if (init->parameter_count || init->result != XR_XIR_UNIT ||
                (module->generics && module->generics[d->modules[m].initializer].parameter_count)) status = XR_XIR_BAD_TYPE;
        }
    }
    if (status == XR_XIR_OK) {
        for (uint32_t f = 0; f < module->function_count; ++f) {
            context->location = (XrXirDiagnostic) {XR_XIR_OK, f, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE, 0};

            if (module->declarations && module->declarations->functions[f].test_role &&
                (module->functions[f].parameter_count || module->functions[f].result != XR_XIR_UNIT ||
                 (module->generics && module->generics[f].parameter_count))) {
                status = XR_XIR_BAD_TYPE;
                break;
            }
            /* The private CTFE view starts from the admitted whole Checked owner.
             * Only its executable bodies undergo physical instruction admission. */
            if (physical_scope && !physical_scope[f]) continue;
            status=xir_literal_type_names(&context->remaining,module,construction,f,&context->literal_type_names);
            if (status==XR_XIR_OK) status = verify_function(&module->functions[f], module->stage, context, signature_constraints_proved);
            if (status != XR_XIR_OK)
                break;
        }
    }
    if(status==XR_XIR_OK)status=xir_compile_class_stage_verify(module,context->control);
    return status;
}
XR_FUNC XrXirStatus xir_compile_view_prepare_ordinary(const XrXirCompileContext *compile_context,
    XirEffectInput input,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    VerifyContext context={*compile_context,
        {XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0},input.module,
        {compile_context->resources,NULL},{compile_context->resources,NULL,0},NULL,0,false,input.construction,input.control,{0},
        {.control=input.control,.remaining=compile_context->limits.instructions}};
    XrXirStatus status=xir_receive_poll(input.control);
    if(status==XR_XIR_OK)status=structure_verify_ordinary(&context,input.construction,NULL);
    xr_compile_resources_free(context.graph_storage);
    xir_type_scratch_free(&context.pending);xr_xir_constraint_scratch_free(&context.scratch);
    context.location.status=status;if (diagnostic) *diagnostic=context.location;return status;
}
typedef struct ViewCellAccessOperation {
    XrXirCellProvenance *owner;
    XrXirCompileContext remaining;
    XirViewAccessCells cells;
    uint64_t bytes;
    const XrXirModule *module;
    XrXirDiagnostic *diagnostic;
} ViewCellAccessOperation;
XR_FUNC XrXirStatus xir_compile_view_cell_access_verified_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    const XrXirConstruction *construction=input.construction;
    if(!construction)return XR_XIR_BAD_STRUCTURE;
    if (!xir_compile_context_valid(context) || !module) return XR_XIR_BAD_STRUCTURE;
    ViewCellAccessOperation held={.module=module,.diagnostic=diagnostic};
    uint64_t fixed=sizeof(held)+12u*sizeof(uint64_t);
    if (context->limits.frame_bytes<fixed) return XR_XIR_BUDGET;
    XrXirStatus status=xr_xir_compile_cell_provenance_verified(context,module,&held.owner,diagnostic);
    if (status==XR_XIR_OK && !held.owner) status=XR_XIR_BAD_STRUCTURE;
    if (status==XR_XIR_OK) status=cell_proof_resident_bytes(held.owner,&held.bytes);
    if (status==XR_XIR_OK && held.bytes>context->limits.frame_bytes-fixed) status=XR_XIR_BUDGET;
    if (status==XR_XIR_OK) {
        held.remaining=*context;held.remaining.limits.frame_bytes-=fixed+held.bytes;
        held.cells=(XirViewAccessCells){.owner=held.owner,.role=xr_xir_cell_provenance_role,
            .effects=effects,.control=input.control,.construction=construction};
        status=xir_compile_view_access_cells_verified(&held.remaining,module,&held.cells,diagnostic);
    }
    xr_xir_compile_cell_provenance_free(held.owner);return status;
}
static XrXirStatus structure_verify_scope(const XrXirCompileContext *compile_context,
    XirEffectInput input,const XrXirEffects *source_effects,const uint8_t *physical_scope,
    XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    const XrXirConstruction *construction=input.construction;
    XrCompileRequestControl *control=input.control;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus poll=xir_receive_poll(control);
    if(poll!=XR_XIR_OK) {
        if(diagnostic)*diagnostic=(XrXirDiagnostic){poll,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        return poll;
    }
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    if (!remaining) {
        if (diagnostic)
            *diagnostic = (XrXirDiagnostic) {XR_XIR_BAD_STRUCTURE, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE, 0};
        return XR_XIR_BAD_STRUCTURE;
    }
    VerifyContext context = {*remaining,
                             {XR_XIR_OK, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE, 0}, module, {remaining->resources,NULL}, {remaining->resources,NULL,0}, NULL, 0, false,construction,control,{0}, {.control=control,.remaining=remaining->limits.instructions}};
    XrXirStatus status=structure_verify_ordinary(&context,construction,physical_scope);
    xr_compile_resources_free(context.graph_storage);
    context.graph_storage = NULL; context.graph_capacity = 0;
    if (status == XR_XIR_OK) status = xir_compile_view_module_boundary_input(&context.remaining,(XirEffectInput){module,construction,control},&context.location);
    if (status == XR_XIR_OK) {
        XrXirCellProvenance *cell_proof = NULL;
        status = xr_xir_compile_cell_provenance_verified(&context.remaining, module, &cell_proof, &context.location);
        xr_xir_compile_cell_provenance_free(cell_proof);
    }
    /* A closed module and its template Source have distinct inventories.
     * Both use this caller's limits and ledger, never the retained owner's
     * former limits. Provenance shape rejects a nested closed Source first. */
    if (status == XR_XIR_OK && module->provenance)
        status = verify_provenance(module, compile_context, source_effects,control,&context.location);
    context.location.status = status;
    *remaining = context.remaining;
    if (diagnostic)
        *diagnostic = context.location;
    xir_type_scratch_free(&context.pending);
    xr_xir_constraint_scratch_free(&context.scratch);
    return status;
}

static XrXirStatus structure_verify_source(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,XrXirDiagnostic *diagnostic) {
    return structure_verify_scope(context,input,source_effects,NULL,diagnostic);
}

XrXirStatus xr_xir_compile_structure_verify_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, XrXirDiagnostic *diagnostic) {
    return structure_verify_source(context,(XirEffectInput){module,construction,NULL},NULL,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_structure_verify_input(const XrXirCompileContext *context,
    XirEffectInput input,XrXirDiagnostic *diagnostic) {
    return structure_verify_source(context,input,NULL,diagnostic);
}

/* Every use repeats complete current Source admission before consuming this
 * call's retained derivation. No stored address authorizes an input field. */
XR_FUNC XrXirStatus xir_compile_verify_source_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    const XrXirModule *source=input.module;
    if (!xir_compile_context_valid(context) || !effects || !source || !source->provenance ||
        source->provenance->kind!=XR_XIR_EVIDENCE_TEMPLATE) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status=structure_verify_source(context,input,NULL,&location);
    if (status==XR_XIR_OK) status=xir_effects_source_body_match_input(context,input,effects);
    if (status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_OWNED);
    }
    location.status=status;if (diagnostic) *diagnostic=location;
    return status;
}
XR_FUNC XrXirStatus xr_xir_compile_verify_source_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *source,const XrXirConstruction *construction,
    const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    return xir_compile_verify_source_effects_input(context,(XirEffectInput){source,construction,NULL},effects,diagnostic);
}

/* Reusing an owned derivation never substitutes for a current proof. The
 * terminal replays all finite relations after any declaration-read callbacks. */
XR_FUNC XrXirStatus xir_compile_verify_raw_source_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    const XrXirModule *source=input.module;
    if(!xir_compile_context_valid(context) || !source || source->provenance || !effects) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status=structure_verify_source(context,input,NULL,&location);
    if(status==XR_XIR_OK) status=xir_effects_source_body_match_input(context,input,effects);
    if(status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_OWNED);
    }
    if(status==XR_XIR_OK) status=xir_effects_raw_source_terminal_input(context,input,effects);
    location.status=status;if(diagnostic) *diagnostic=location;
    return status;
}
XR_FUNC XrXirStatus xir_compile_verify_raw_source_effects(const XrXirCompileContext *context,
    const XrXirModule *source,const XrXirConstruction *construction,
    const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    return xir_compile_verify_raw_source_effects_input(context,(XirEffectInput){source,construction,NULL},effects,diagnostic);
}

/* Receiving facts are independently derived from the destination. Only the
 * immutable Source derivation is borrowed through full fresh correspondence. */
static XrXirStatus verify_effects_body(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,const uint8_t *physical_scope,XrXirDiagnostic *diagnostic);

static XrXirStatus verify_provenance_effects_scope(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,const uint8_t *physical_scope,
    XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if (!source_effects) return verify_effects_body(context,input,NULL,physical_scope,diagnostic);
    if (!xir_compile_context_valid(context) || !module || !module->provenance ||
        !xir_effect_kind_is_closed(module->provenance->kind)) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status=structure_verify_scope(context,input,source_effects,physical_scope,&location);
    if (status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,NULL,NULL,EFFECT_DECLARATION_OWNED);
    }
    location.status=status;if (diagnostic) *diagnostic=location;
    return status;
}
XR_FUNC XrXirStatus xir_compile_verify_provenance_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,XrXirDiagnostic *diagnostic) {
    return verify_provenance_effects_scope(context,input,source_effects,NULL,diagnostic);
}

XR_FUNC XrXirStatus xir_compile_verify_ctfe_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,const uint8_t *physical_scope,
    XrXirDiagnostic *diagnostic) {
    if (!input.module || input.module->stage!=XR_XIR_LOWERED || !physical_scope)
        return XR_XIR_BAD_STRUCTURE;
    return verify_provenance_effects_scope(context,input,source_effects,physical_scope,diagnostic);
}

XR_FUNC XrXirStatus xr_xir_compile_verify_provenance_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module,const XrXirConstruction *construction,
    const XrXirEffects *source_effects,XrXirDiagnostic *diagnostic) {
    return xir_compile_verify_provenance_effects_input(context,(XirEffectInput){module,construction,NULL},source_effects,diagnostic);
}

/* The same complete checker consumes either freshly inferred facts or the
 * private prepared owner; neither path omits declarations or permissions. */
static XrXirStatus verify_effects_body(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,const uint8_t *physical_scope,
    XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location = {XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status = structure_verify_scope(context,input,NULL,physical_scope,&location);
    XrXirEffects *current=NULL;
    if (status == XR_XIR_OK) status=xir_effects_infer_lifetimes_input(context,input,&current,&location);
    if (status == XR_XIR_OK) {
        XrXirCompileContext remaining = *context;
        status = declaration_effects_verify(input,&remaining,&location,current,NULL,EFFECT_DECLARATION_OWNED);
        if (status == XR_XIR_OK && effects)
            status = declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_OWNED);
    }
    xr_xir_compile_effects_free(current);
    location.status = status;
    if (diagnostic) *diagnostic = location;
    return status;
}
XR_FUNC XrXirStatus xr_xir_compile_verify_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module,const XrXirConstruction *construction,
    const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    return verify_effects_body(context,(XirEffectInput){module,construction,NULL},effects,NULL,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_verify_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    return verify_effects_body(context,input,effects,NULL,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_check_effect_declarations(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    if(!xir_compile_context_valid(context)||!input.module||!effects)return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirCompileContext remaining=*context;
    XrXirStatus status=declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_SOURCE);
    location.status=status;
    if(diagnostic)*diagnostic=location;
    return status;
}

/* Complete current-input admission precedes the one receiving semantic owner.
 * Its synchronous lifetime consumer shares physical calls and storage facts. */
static XrXirStatus verify_collected_effects(const XrXirCompileContext *context,
    XirEffectInput input,
    const XrXirEffects *source_effects,XrXirEffects **output, XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context) || !output || *output) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirEffects *owned=NULL;
    XrXirStatus status=structure_verify_source(context,input,source_effects,&location);
    if(status==XR_XIR_OK)status=xir_effects_infer_lifetimes_input(context,input,&owned,&location);
    if (status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,owned,NULL,EFFECT_DECLARATION_OWNED);
    }
    if (status==XR_XIR_OK && !owned) status=XR_XIR_BAD_STRUCTURE;
    location.status=status;if (diagnostic) *diagnostic=location;
    if (status!=XR_XIR_OK) { xr_xir_compile_effects_free(owned);return status; }
    *output=owned;return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_compile_verify_owned_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction,
    XrXirEffects **output, XrXirDiagnostic *diagnostic) {
    return xir_compile_verify_owned_effects_input(context,(XirEffectInput){module,construction,NULL},output,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_verify_owned_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    if (!input.module || !input.module->provenance || input.module->provenance->kind!=XR_XIR_EVIDENCE_TEMPLATE)
        return XR_XIR_BAD_STRUCTURE;
    return verify_collected_effects(context,input,NULL,output,diagnostic);
}
XR_FUNC XrXirStatus xr_xir_compile_verify_analyzed_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction,
    XrXirEffects **output, XrXirDiagnostic *diagnostic) {
    return verify_collected_effects(context,(XirEffectInput){module,construction,NULL},NULL,output,diagnostic);
}
/* The destination collector still reconstructs all receiving facts. Its
 * genuine Source owner must already have passed full current input admission. */
XR_FUNC XrXirStatus xr_xir_compile_verify_receiving_effects_v2(const XrXirCompileContext *context,
    const XrXirModule *module,const XrXirConstruction *construction,
    const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    return xir_compile_verify_receiving_effects_input(context,(XirEffectInput){module,construction,NULL},source_effects,output,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_verify_receiving_effects_input(const XrXirCompileContext *context,
    XirEffectInput input,const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    if (source_effects && (!input.module || !input.module->provenance ||
        !xir_effect_kind_is_closed(input.module->provenance->kind))) return XR_XIR_BAD_STRUCTURE;
    return verify_collected_effects(context,input,source_effects,output,diagnostic);
}
XrXirStatus xr_xir_compile_verify_v2(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, XrXirDiagnostic *diagnostic) {
    return xr_xir_compile_verify_effects_v2(context,module,construction,NULL,diagnostic);
}

/* Receiving clones share the admitted lifetime and effect derivation. */
static XrXirStatus verify_optional_effects(const XrXirCompileContext *context,
    XirEffectInput input,
    const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    if(!xir_compile_context_valid(context) || !output || *output || !input.module) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirEffects *owned=NULL;
    XrXirStatus status=structure_verify_source(context,input,source_effects,&location);
    if(status==XR_XIR_OK)status=xir_effects_infer_lifetimes_input(context,input,&owned,&location);
    if(status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,owned,NULL,EFFECT_DECLARATION_OPTIONAL);
    }
    location.status=status;if(diagnostic) *diagnostic=location;
    if(status!=XR_XIR_OK) { xr_xir_compile_effects_free(owned);return status; }
    *output=owned;return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_compile_verify_receiving_collect(const XrXirCompileContext *context,
    XirEffectInput input,
    const XrXirEffects *source_effects,XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if(!module || module->stage!=XR_XIR_CHECKED || !module->provenance ||
        !xir_effect_kind_is_closed(module->provenance->kind)) return XR_XIR_BAD_STRUCTURE;
    return verify_optional_effects(context,input,source_effects,output,diagnostic);
}
XR_FUNC XrXirStatus xir_compile_verify_built_collect(const XrXirCompileContext *context,
    XirEffectInput input,
    XrXirEffects **output,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if(!module || module->stage!=XR_XIR_BUILT || module->provenance) return XR_XIR_BAD_STRUCTURE;
    return verify_optional_effects(context,input,NULL,output,diagnostic);
}

/* The copy is a new current input. The owned relation supplies data only;
 * structure, provenance, permissions and every finite equation are replayed. */
XR_FUNC XrXirStatus xir_compile_verify_receiving_replay(const XrXirCompileContext *context,
    XirEffectInput input,
    const XrXirEffects *source_effects,const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if(!xir_compile_context_valid(context) || !module || module->stage!=XR_XIR_CHECKED ||
        !module->provenance || !xir_effect_kind_is_closed(module->provenance->kind) || !effects)
        return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status=structure_verify_source(context,input,source_effects,&location);
    if(status==XR_XIR_OK) status=xir_effects_source_body_match_input(context,input,effects);
    if(status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_OWNED);
    }
    if(status==XR_XIR_OK) status=xir_effects_receiving_terminal_input(context,input,effects);
    location.status=status;if(diagnostic) *diagnostic=location;
    return status;
}

XR_FUNC XrXirStatus xir_compile_verify_built_replay(const XrXirCompileContext *context,
    XirEffectInput input,
    const XrXirEffects *effects,XrXirDiagnostic *diagnostic) {
    const XrXirModule *module=input.module;
    if(!xir_compile_context_valid(context) || !module || module->stage!=XR_XIR_CHECKED ||
        module->provenance || !effects) return XR_XIR_BAD_STRUCTURE;
    XrXirDiagnostic location={XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirStatus status=structure_verify_source(context,input,NULL,&location);
    if(status==XR_XIR_OK) status=xir_effects_built_copy_match_input(context,input,effects);
    if(status==XR_XIR_OK) {
        XrXirCompileContext remaining=*context;
        status=declaration_effects_verify(input,&remaining,&location,effects,NULL,EFFECT_DECLARATION_OWNED);
    }
    if(status==XR_XIR_OK) status=xir_effects_built_copy_terminal_input(context,input,effects);
    location.status=status;if(diagnostic) *diagnostic=location;
    return status;
}
