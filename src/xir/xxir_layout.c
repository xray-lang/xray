/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_layout.c - Target-bound scalar layout authority
 *
 * KEY CONCEPT:
 *   Physical consumers read frozen offsets; only this service chooses layouts.
 */

#include "xxir_internal.h"
#include "xxir_layout_input_internal.h"
#include "xxir_compile_memory.h"
#include "xxir_types.h"
#include "xxir_operand_roles.h"
#include "xxir_value_place.h"
#include "xxir_view_types_internal.h"
#include "../base/xmalloc.h"

static bool layout_equal(XrXirLayout left, XrXirLayout right) {
    return left.size == right.size && left.alignment == right.alignment;
}

static XrXirStatus layout_control_poll(XrCompileRequestControl *control) {
    return control ? xir_compile_resource_status(xr_compile_request_control_poll(control)) : XR_XIR_OK;
}

#include "xxir_layout_input.inc.c"


static XrXirStatus layout_function_bounds(const XrXirModule *module) {
    for (uint32_t f = 0; f < module->function_count; ++f) {

        const XrXirFunction *function = &module->functions[f];
        uint64_t slots = (uint64_t)function->parameter_count + function->instruction_count;
        if (slots > UINT32_MAX / 2 || slots > SIZE_MAX / (sizeof(uint32_t) * 2)) return XR_XIR_BUDGET;
    }
    return XR_XIR_OK;
}

static XrXirStatus layout_structure(const XrXirModule *module, const XrXirCompileContext *context, XrCompileRequestControl *control) {
    XrXirStatus status = xr_xir_compile_types_structure_verify(context, module->types);
    if (status == XR_XIR_OK) status = xr_xir_compile_declarations_verify(context,
        module->declarations, module->types, module->function_count, module->linkage_kind, control);
    return status == XR_XIR_OK ? layout_function_bounds(module) : status;
}

static XrXirStatus layout_outgoing(const LayoutInputRequest *request,
    const XirInputFunctionHead *function,uint32_t index,uint32_t *output) {
    const XrXirCompileContext *budget=request->context;
    uint32_t outgoing=*output,result_flags=0;
    XrXirStatus result_status=xr_xir_compile_view_type_flags(budget,request->input->domain.types,function->result,&result_flags);
    if (result_status!=XR_XIR_OK) return result_status;
    if (result_flags) outgoing=2;
    uint32_t phi_count=0;bool borrowed_phi=false;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        if (request->control && !(i&255u)) {
            XrXirStatus controlled=layout_control_poll(request->control);
            if (controlled!=XR_XIR_OK) return controlled;
        }

        XrXirInstruction storage;const XrXirInstruction *op=NULL;
        XrXirStatus reading=request->input->instruction(budget,request->input->owner,index,i,&storage,&op);
        if (reading!=XR_XIR_OK) return reading;
        if (!op) return XR_XIR_BAD_STRUCTURE;
        uint32_t count = op->op == XR_XIR_OUTPUT || op->op == XR_XIR_WRITE_STREAM || op->op==XR_XIR_ITERATOR_NTH ? 1 :
            xr_xir_op_references_function(op->op) || op->op == XR_XIR_INVOKE_INDIRECT || op->op == XR_XIR_CALL_INDIRECT ||
            op->op == XR_XIR_PRINT || op->op == XR_XIR_CHANNEL_SELECT || op->op == XR_XIR_MAP_NEW || op->op == XR_XIR_MAP_LITERAL || op->op == XR_XIR_SET_NEW || op->op == XR_XIR_FIXED_ARRAY_NEW || op->op == XR_XIR_ARRAY_NEW || op->op == XR_XIR_STRUCT_NEW ||
            op->op == XR_XIR_ENUM_NEW || op->op == XR_XIR_CLASS_NEW || op->op == XR_XIR_SLOT_GROUP_INIT ? op->args[1] : 0;
        if(xr_xir_op_is_scoped_spawn(op->op)) {
            uint32_t first=0;
            if(!xr_xir_direct_argument_range(op,&first,&count))return XR_XIR_BAD_STRUCTURE;
        }
        if(op->op==XR_XIR_CHANNEL_SELECT) {
            uint32_t timeout=op->immediate==2?1u:0u;
            if(op->args[1]<=timeout)return XR_XIR_BAD_STRUCTURE;
            count=op->args[1]-timeout;
        }
        if (op->op==XR_XIR_TUPLE_NEW) {
            const XrXirTypeNode *tuple=xr_xir_tuple_signature(request->input->domain.types,op->type);
            if (!tuple) return XR_XIR_BAD_TYPE;
            count=tuple->parameter_count;
        }
        if (op->op==XR_XIR_TUPLE_NEW || op->op==XR_XIR_NULLABLE_SOME || op->op==XR_XIR_PHI) {
            uint32_t flags=0;
            XrXirStatus borrowed=xr_xir_compile_view_type_flags(budget,request->input->domain.types,op->type,&flags);
            if (borrowed!=XR_XIR_OK) return borrowed;
            if (op->op==XR_XIR_PHI) {phi_count+=op->type!=XR_XIR_UNIT;borrowed_phi|=flags!=0;}
            else if (flags) {
                if (count==UINT32_MAX) return XR_XIR_BUDGET;
                count=op->op==XR_XIR_TUPLE_NEW?count+1u:2u;
            }
        }
        if (borrowed_phi && phi_count>outgoing) outgoing=phi_count;
        if (op->op!=XR_XIR_PHI) { phi_count=0;borrowed_phi=false; }
        else if (i+1u<function->instruction_count) {
            XrXirInstruction next_storage;const XrXirInstruction *next=NULL;
            reading=request->input->instruction(budget,request->input->owner,index,i+1u,&next_storage,&next);
            if (reading!=XR_XIR_OK) return reading;
            if (!next) return XR_XIR_BAD_STRUCTURE;
            if (next->op!=XR_XIR_PHI) { phi_count=0;borrowed_phi=false; }
        }
        if (op->op==XR_XIR_VIEW_CLEANUP) count=op->args[1];
        else if (op->op>=XR_XIR_VIEW_NEW && op->op<=XR_XIR_VIEW_END && count<2) count=2;
        if (count > outgoing) outgoing = count;
    }
    *output=outgoing;return XR_XIR_OK;
}

static XrXirStatus function_layout(const LayoutInputRequest *request,uint32_t index,
    XrXirFunctionLayout *layout,bool create) {
    const XrXirCompileContext *budget=request->context;
    XrXirStatus allocation_status=XR_XIR_OK;
    XirInputFunctionHead head;
    XrXirStatus head_status=request->input->head(budget,request->input->owner,index,&head);
    if (head_status!=XR_XIR_OK) return head_status;
    const XirInputFunctionHead *function=&head;
    uint64_t maximum=(uint64_t)head.parameter_count+head.instruction_count;
    if (maximum>UINT32_MAX/2 || maximum>SIZE_MAX/(2*sizeof(uint32_t))) return XR_XIR_BUDGET;
    uint32_t slots=(uint32_t)maximum;
    if (create) {
        layout->slot_count = slots;
        layout->offsets = xir_compile_calloc(budget, slots, sizeof(*layout->offsets), &allocation_status);
        layout->owned_offsets = xir_compile_calloc(budget, (size_t) slots * 2, sizeof(*layout->owned_offsets), &allocation_status);
        if (slots && (!layout->offsets || !layout->owned_offsets))
            return allocation_status;
        if (function->parameter_count) {
            layout->parameters = xir_compile_calloc(budget, function->parameter_count, sizeof(*layout->parameters), &allocation_status);
            if (!layout->parameters)
                return allocation_status;
        }
    } else if (layout->slot_count != slots || (!!slots!=!!layout->offsets) || (!!slots!=!!layout->owned_offsets) ||
               (function->parameter_count && !layout->parameters) ||
               (!function->parameter_count && layout->parameters)) {
        return XR_XIR_BAD_LAYOUT;
    }
    if (!create) {
        XrXirStatus status=layout_storage(budget,layout->offsets,slots,sizeof(uint32_t),_Alignof(uint32_t));
        if (status==XR_XIR_OK) status=layout_storage(budget,layout->owned_offsets,(size_t)slots*2,
            sizeof(uint32_t),_Alignof(uint32_t));
        if (status==XR_XIR_OK) status=layout_storage(budget,layout->parameters,head.parameter_count,
            sizeof(XrXirLayout),_Alignof(XrXirLayout));
        if (status!=XR_XIR_OK) return status;
    }
    uint32_t bytes = 0, owned = 0, outgoing = 0;
    for (uint32_t slot = 0; slot < slots; ++slot) {
        if (request->control && !(slot&255u)) {
            XrXirStatus controlled=layout_control_poll(request->control);
            if (controlled!=XR_XIR_OK) return controlled;
        }

        LayoutInputSlot field;
        XrXirStatus reading=layout_read_slot(request,function,index,slot,&field);
        if (reading!=XR_XIR_OK) return reading;
        XrXirPlaceKind place=field.place;
        if (place == XR_XIR_PLACE_CELL || place == XR_XIR_PLACE_SLOT ||
            place == XR_XIR_PLACE_FIELD || place == XR_XIR_PLACE_INDEX || place == XR_XIR_PLACE_OBJECT) {
            if (create) ((uint32_t *) layout->offsets)[slot] = UINT32_MAX;
            else if (layout->offsets[slot] != UINT32_MAX) return XR_XIR_BAD_LAYOUT;
            continue;
        }
        XrXirLayout physical;
        XrXirType type = field.type;
        XrXirStatus status = xr_xir_compile_layout(budget, request->input->domain.types, type, request->target, XR_XIR_LAYOUT_FRAME, &physical);
        if (status != XR_XIR_OK)
            return status;
        bool phi = field.phi;
        uint32_t offset = physical.size ? bytes : UINT32_MAX;
        uint32_t stride = physical.size;
        if (phi) physical.size *= 2;
        if (physical.size > UINT32_MAX - bytes ||
            (uint64_t) bytes + physical.size > budget->limits.frame_bytes)
            return XR_XIR_BUDGET;
        bytes += physical.size;
        if (create)
            ((uint32_t *) layout->offsets)[slot] = offset;
        else if (layout->offsets[slot] != offset)
            return XR_XIR_BAD_LAYOUT;
        if (xr_xir_type_is_owned(request->input->domain.types, type)) {
            if (create) ((uint32_t *) layout->owned_offsets)[owned] = offset;
            else if (owned >= layout->owned_count || layout->owned_offsets[owned] != offset)
                return XR_XIR_BAD_LAYOUT;
            ++owned;
            if (phi) {
                if (create) ((uint32_t *) layout->owned_offsets)[owned] = offset + stride;
                else if (owned >= layout->owned_count || layout->owned_offsets[owned] != offset + stride)
                    return XR_XIR_BAD_LAYOUT;
                ++owned;
            }
        }
        if (slot < function->parameter_count) {
            uint32_t flags=0;
            status=xr_xir_compile_view_type_flags(budget,request->input->domain.types,type,&flags);
            if (status!=XR_XIR_OK) return status;
            if (flags) outgoing=2;
            status = xr_xir_compile_layout(budget, request->input->domain.types, type, request->target, XR_XIR_LAYOUT_PARAMETER, &physical);
            if (status != XR_XIR_OK)
                return status;
            if (create)
                ((XrXirLayout *) layout->parameters)[slot] = physical;
            else if (!layout_equal(layout->parameters[slot], physical))
                return XR_XIR_BAD_LAYOUT;
        }
    }
    XrXirLayout result;
    if(function->consume_parameter_count&&!outgoing)outgoing=1;
    XrXirStatus outgoing_status=layout_outgoing(request,function,index,&outgoing);
    if (outgoing_status!=XR_XIR_OK) return outgoing_status;
    uint32_t paths = 0;
    XrXirStatus path_status = layout_path_capacity(request,function,index,&paths);
    if (path_status != XR_XIR_OK) return path_status;
    uint64_t physical_bytes = bytes + (uint64_t) outgoing * sizeof(XrXirValue) +
        (uint64_t) paths * sizeof(XrXirValuePathStep);
    if (physical_bytes > UINT32_MAX || physical_bytes > budget->limits.frame_bytes) return XR_XIR_BUDGET;
    XrXirStatus status = xr_xir_compile_layout(budget, request->input->domain.types, function->result, request->target, XR_XIR_LAYOUT_RESULT, &result);
    if (status != XR_XIR_OK)
        return status;
    if (create) {
        layout->result = result;
        layout->frame_bytes = bytes;
        layout->owned_count = owned;
        layout->outgoing_count = outgoing;
        layout->path_count = paths;
    } else if (!layout_equal(layout->result, result) || layout->frame_bytes != bytes ||
               layout->owned_count != owned || layout->outgoing_count != outgoing || layout->path_count != paths) {
        return XR_XIR_BAD_LAYOUT;
    }
    return XR_XIR_OK;
}

XrXirStatus xr_xir_compile_layout_build(XrXirArtifact *artifact, XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = artifact->context;
    XrXirCompileContext *budget = &compile_state;
    XrXirStatus status = layout_structure(&artifact->module, budget, control);
    if (status != XR_XIR_OK)
        return status;
    artifact->layouts = xir_compile_calloc(&artifact->context, artifact->module.function_count, sizeof(*artifact->layouts), &allocation_status);
    if (!artifact->layouts)
        return allocation_status;
    XirLayoutInput input=layout_raw_input(&artifact->module);
    LayoutInputRequest request={budget,&input,&artifact->target,control};
    for (uint32_t f = 0; f < artifact->module.function_count; ++f) {
        status=layout_control_poll(control);
        if (status!=XR_XIR_OK) return status;
        status = function_layout(&request,f,&artifact->layouts[f],true);
        if (status != XR_XIR_OK)
            return status;
    }
    return XR_XIR_OK;
}

/* A private CTFE layout keeps original function ordinals. The worklist
 * visits every direct entry reference, including references in untaken blocks. */
static XrXirStatus ctfe_layout_enqueue(uint32_t function_count, int64_t entry,
    uint8_t *reachable, uint32_t *queue, uint32_t *length) {
    if (entry < 0 || (uint64_t)entry >= function_count) return XR_XIR_BAD_STRUCTURE;
    uint32_t function = (uint32_t)entry;
    if (!reachable[function]) {
        reachable[function] = 1;
        queue[(*length)++] = function;
    }
    return XR_XIR_OK;
}

static XrXirStatus ctfe_layout_reachability(const XrXirArtifact *artifact,
    const XirCtfeFrameScope *scope, XrCompileRequestControl *control, uint8_t **output) {
    const XrXirModule *module = &artifact->module;
    const XrXirCompileContext *context = &artifact->context;
    uint32_t count = module->function_count;
    if (!scope->roots || !scope->count || !count) return XR_XIR_BAD_STRUCTURE;
    if (scope->count > context->limits.functions) return XR_XIR_BUDGET;
    XrXirStatus status = layout_control_poll(control);
    if (status == XR_XIR_OK)
        status = layout_storage(context, scope->roots, scope->count,
            sizeof(*scope->roots), _Alignof(uint32_t));
    if (status == XR_XIR_OK)
        status = layout_storage(context, module->functions, count,
            sizeof(*module->functions), _Alignof(XrXirFunction));
    uint8_t *reachable = xir_compile_calloc(context, count, sizeof(*reachable), &status);
    uint32_t *queue = xir_compile_calloc(context, count, sizeof(*queue), &status);
    uint32_t length = 0;
    for (uint32_t root = 0; status == XR_XIR_OK && root < scope->count; ++root) {
        if (!(root & 255u)) status = layout_control_poll(control);
        if (status == XR_XIR_OK)
            status = ctfe_layout_enqueue(count, scope->roots[root], reachable, queue, &length);
    }
    for (uint32_t next = 0; status == XR_XIR_OK && next < length; ++next) {
        status = layout_control_poll(control);
        if (status != XR_XIR_OK) break;
        const XrXirFunction *function = &module->functions[queue[next]];
        status = layout_storage(context, function->instructions, function->instruction_count,
            sizeof(*function->instructions), _Alignof(XrXirInstruction));
        for (uint32_t i = 0; status == XR_XIR_OK && i < function->instruction_count; ++i) {
            if (i && !(i & 255u)) status = layout_control_poll(control);
            if (status != XR_XIR_OK) break;
            const XrXirInstruction *op = &function->instructions[i];
            if (xir_ctfe_references_entry(op->op))
                status = ctfe_layout_enqueue(count, op->immediate, reachable, queue, &length);
        }
    }
    xr_compile_resources_free(queue);
    if (status == XR_XIR_OK) *output = reachable;
    else xr_compile_resources_free(reachable);
    return status;
}

XR_FUNC XrXirStatus xir_ctfe_layout_build(XrXirArtifact *artifact, XirCtfeFrameScope *scope,
    XrCompileRequestControl *control) {
    if (!artifact || !scope || artifact->layouts || scope->reachable ||
        !xir_compile_context_valid(&artifact->context)) return XR_XIR_BAD_STRUCTURE;
    if (artifact->module.stage != XR_XIR_LOWERED) return XR_XIR_BAD_STAGE;
    const XrXirCompileContext *context = &artifact->context;
    uint8_t *reachable = NULL;
    XrXirStatus status = ctfe_layout_reachability(artifact, scope, control, &reachable);
    if (status != XR_XIR_OK) return status;
    status = layout_structure(&artifact->module, context, control);

    uint32_t count = artifact->module.function_count;
    artifact->layouts = xir_compile_calloc(context, count, sizeof(*artifact->layouts), &status);
    XirLayoutInput input = layout_raw_input(&artifact->module);
    LayoutInputRequest request = {context, &input, &artifact->target, control};
    for (uint32_t f = 0; status == XR_XIR_OK && f < count; ++f) {
        if (!(f & 255u)) status = layout_control_poll(control);
        if (status == XR_XIR_OK && reachable[f])
            status = function_layout(&request, f, &artifact->layouts[f], true);
    }
    if (status == XR_XIR_OK) status = layout_control_poll(control);
    if (status == XR_XIR_OK) scope->reachable = reachable;
    else xr_compile_resources_free(reachable);
    return status;
}

static bool ctfe_layout_empty(const XrXirFunctionLayout *layout) {
    return !layout->slot_count && !layout->frame_bytes && !layout->offsets && !layout->parameters &&
        layout_equal(layout->result, (XrXirLayout){0}) && !layout->owned_count &&
        !layout->owned_offsets && !layout->outgoing_count && !layout->path_count;
}

/* Reconstruct reachability from the receiving artifact and expected roots,
 * rather than using the producer's mask to decide which rows to verify. */
XR_FUNC XrXirStatus xir_ctfe_layout_match_verified(const XrXirArtifact *artifact,
    const XirCtfeFrameScope *scope, XrCompileRequestControl *control) {
    if (!artifact || !scope || !xir_compile_context_valid(&artifact->context)) return XR_XIR_BAD_STRUCTURE;
    if (artifact->module.stage != XR_XIR_LOWERED) return XR_XIR_BAD_STAGE;
    if (!artifact->layouts || !scope->reachable) return XR_XIR_BAD_LAYOUT;
    const XrXirCompileContext *context = &artifact->context;
    uint32_t count = artifact->module.function_count;
    XrXirStatus status = layout_storage(context, artifact->layouts, count,
        sizeof(*artifact->layouts), _Alignof(XrXirFunctionLayout));
    if (status == XR_XIR_OK) status = layout_storage(context, scope->reachable, count,
        sizeof(*scope->reachable), _Alignof(uint8_t));
    uint8_t *reachable = NULL;
    if (status == XR_XIR_OK) status = ctfe_layout_reachability(artifact, scope, control, &reachable);
    if (status == XR_XIR_OK) status = layout_structure(&artifact->module, context, control);

    XirLayoutInput input = layout_raw_input(&artifact->module);
    LayoutInputRequest request = {context, &input, &artifact->target, control};
    for (uint32_t f = 0; status == XR_XIR_OK && f < count; ++f) {
        if (!(f & 255u)) status = layout_control_poll(control);
        if (status != XR_XIR_OK) break;
        XrXirFunctionLayout *layout = &artifact->layouts[f];
        if (reachable[f] != scope->reachable[f]) status = XR_XIR_BAD_LAYOUT;
        else if (reachable[f]) status = function_layout(&request, f, layout, false);
        else if (!ctfe_layout_empty(layout)) status = XR_XIR_BAD_LAYOUT;
    }
    xr_compile_resources_free(reachable);
    return status == XR_XIR_OK ? layout_control_poll(control) : status;
}

XR_FUNC XrXirStatus xir_layout_input_match(const XrXirCompileContext *context,
    const XirLayoutInput *input,const XrXirTarget *target,XrXirFunctionLayout *layouts) {
    if (!xir_compile_context_valid(context) || !input || !input->owner || !input->head ||
        !input->instruction || !target || (input->domain.function_count && !layouts)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=layout_storage(context,layouts,input->domain.function_count,
        sizeof(XrXirFunctionLayout),_Alignof(XrXirFunctionLayout));
    if (status!=XR_XIR_OK) return status;
    LayoutInputRequest request={context,input,target,NULL};
    for (uint32_t f=0;f<input->domain.function_count;++f) {
        status=function_layout(&request,f,&layouts[f],false);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus layout_match(const XrXirArtifact *artifact,const XrXirCompileContext *budget) {
    XirLayoutInput input=layout_raw_input(&artifact->module);
    return xir_layout_input_match(budget,&input,&artifact->target,artifact->layouts);
}

/* The calling artifact checker has just completed all metadata admission.
 * This matcher retains no caller proof and never crosses a request boundary. */
XR_FUNC XrXirStatus xr_xir_compile_layout_match_verified(const XrXirArtifact *artifact) {
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    if (artifact->module.stage != XR_XIR_LOWERED)
        return (!artifact->layouts && (xr_xir_target_unbound(&artifact->target) || xr_xir_target_is_host(&artifact->target))) ? XR_XIR_OK : XR_XIR_BAD_LAYOUT;
    if (!artifact->layouts) return XR_XIR_BAD_LAYOUT;
    XrXirCompileContext budget = artifact->context;
    XrXirStatus status = layout_function_bounds(&artifact->module);
    return status == XR_XIR_OK ? layout_match(artifact, &budget) : status;
}

XrXirStatus xr_xir_compile_layout_verify(const XrXirArtifact *artifact) {
    if (!artifact) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = artifact->context;
    XrXirCompileContext *budget = &compile_state;
    if (artifact->module.stage != XR_XIR_LOWERED)
        return (!artifact->layouts && (xr_xir_target_unbound(&artifact->target) || xr_xir_target_is_host(&artifact->target)))
            ? XR_XIR_OK : XR_XIR_BAD_LAYOUT;
    if (!artifact->layouts)
        return XR_XIR_BAD_LAYOUT;
    XrXirStatus status = layout_structure(&artifact->module, budget, NULL);
    if (status != XR_XIR_OK)
        return status;
    return layout_match(artifact, budget);
}
