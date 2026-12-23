/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_provenance_match.inc.c - Template to instance function correspondence
 *
 * KEY CONCEPT:
 *   Independent consumers can check structural substitution without a producer arena.
 */
#include <stdio.h>
#include "../types/xty_constraints.h"
#include "../types/xty_match_internal.h"
#include "xxir_defaults_internal.h"
#include "xxir_json_codec_selection.h"
#include "xxir_constraint_proof.h"
#include "xxir_implementation_verify.h"
#include "xxir_type_selection.h"
#include "../types/xty_interface_members.h"
typedef struct ProvenanceMatch {
    const XrXirModule *source, *destination;
    const XrXirOrigin *origins;
    uint32_t count;
    XrXirCompileContext *remaining;
    XrXirDiagnostic *diagnostic;
    XrXirTypeMatchScratch scratch;
    const XrXirProvenance *instance;
    XrCompileRequestControl *control;
} ProvenanceMatch;
#include "xxir_provenance_comptime.inc.c"

/* Instance identity contains ordinary type arguments only. Effect facts belong
 * to the common semantic summary and never select a second body variant. */
static XrXirStatus provenance_ordinary_default(const XrXirOrigin *origin, bool *is_default) {
    if (origin->effect_argument_count || origin->effect_arguments) return XR_XIR_BAD_STRUCTURE;
    *is_default = origin->argument_count == 0;
    return XR_XIR_OK;
}

static XrXirStatus provenance_type(ProvenanceMatch *c,
    uint32_t function, XrXirType declared, XrXirType actual) {
    const XrXirOrigin *origin = &c->origins[function];
    return xr_xir_compile_type_substitution_matches_between_scratch(c->remaining,
        c->source->types, c->destination->types, origin->arguments, origin->argument_count,
        declared, actual, &c->scratch);
}

/* The body that stands for a function chosen by type. `types` are those the
 * call writes, read through the arguments of its own instance. */
static XrXirStatus provenance_selected(ProvenanceMatch *c, const XrXirOrigin *origin, uint32_t function,
    const XrXirType *types, uint32_t count, const XrXirOrigin *target) {
    XirTypeView arguments[XIR_TYPE_SELECTION_BINDERS];
    if (count > XIR_TYPE_SELECTION_BINDERS) return XR_XIR_BUDGET;
    for (uint32_t a = 0; a < count; ++a)
        arguments[a] = (XirTypeView){c->source->types, types[a], c->destination->types,
            origin->arguments, origin->argument_count};
    XirTypeSelected selected;
    XrXirStatus status = xir_type_selection_find(c->source->declarations, c->source->types, function,
        arguments, count, c->control, &selected);
    if (status != XR_XIR_OK) return status;
    if (target->function != (selected.row ? selected.row->implementation : function) ||
        target->argument_count != (selected.row ? selected.count : count)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t a = 0; a < target->argument_count && status == XR_XIR_OK; ++a) {
        bool same = false;
        status = xir_type_view_same(selected.row ? selected.arguments[a] : arguments[a],
            (XirTypeView){.types = c->destination->types, .type = target->arguments[a]}, &same);
        if (status == XR_XIR_OK && !same) status = XR_XIR_BAD_STRUCTURE;
    }
    return status;
}

static XrXirStatus provenance_call_match(ProvenanceMatch *c, const XrXirOrigin *origin,
    const XrXirInstruction *from, const XrXirInstruction *to,uint32_t instruction) {
    if (instruction!=UINT32_MAX) {
        bool constant=false;XrXirStatus status=provenance_comptime_match(c,origin,instruction,to,&constant);
        if (status!=XR_XIR_OK || constant) return status;
    }
    if (to->immediate < 0 || (uint64_t)to->immediate >= c->count || to->type_arguments[0] || to->type_arguments[1])
        return XR_XIR_BAD_STRUCTURE;
    const XrXirOrigin *target = &c->origins[to->immediate];
    const XrXirGeneric *generic = c->source->generics ? &c->source->generics[origin->function] : NULL;
    uint32_t arguments = generic ? generic->argument_count : 0;
    if (from->immediate >= 0 && xir_type_selection_applies(c->source->declarations, (uint32_t)from->immediate)) {
        if (from->type_arguments[0] > arguments || from->type_arguments[1] > arguments - from->type_arguments[0])
            return XR_XIR_BAD_STRUCTURE;
        return provenance_selected(c, origin, (uint32_t)from->immediate,
            generic->arguments + from->type_arguments[0], from->type_arguments[1], target);
    }
    if (target->function != (uint32_t)from->immediate || target->argument_count != from->type_arguments[1])
        return XR_XIR_BAD_STRUCTURE;
    if (from->type_arguments[0] > arguments || target->argument_count > arguments - from->type_arguments[0])
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t a = 0; a < target->argument_count; ++a) {
        XrXirStatus status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, c->destination->types, origin->arguments, origin->argument_count, generic->arguments[from->type_arguments[0] + a], target->arguments[a], &c->scratch);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus provenance_default_match(ProvenanceMatch *c,const XrXirOrigin *origin,
    const XrXirInstruction *from,const XrXirInstruction *to) {
    if(to->args[0] || to->args[1]) return XR_XIR_BAD_STRUCTURE;
    if(from->op==XR_XIR_CALL_DEFAULT) {
        if(to->op!=XR_XIR_CALL || to->targets[0] || to->targets[1]) return XR_XIR_BAD_STRUCTURE;
    } else if(from->op!=XR_XIR_INVOKE_DEFAULT || to->op!=XR_XIR_INVOKE ||
        from->targets[0]!=to->targets[0] || from->targets[1]!=to->targets[1]) return XR_XIR_BAD_STRUCTURE;
    const XrXirArtifact *owner = c->instance->source;
    XrXirStatus status=xir_compile_default_call_verify(c->remaining, c->source,
        owner ? owner->construction : NULL, origin->function, from, c->control);
    if(status!=XR_XIR_OK) return status;
    const XrXirDefaultBinding *binding=NULL;
    const uint32_t *identity=xr_xir_default_identity(from);
    status=xr_xir_compile_default_lookup(c->remaining, c->source, identity[0], identity[1], &binding);
    if(status!=XR_XIR_OK) return status;
    if(!binding) return XR_XIR_BAD_STRUCTURE;
    XrXirInstruction ordinary=*from; ordinary.immediate=binding->function;
    return provenance_call_match(c,origin,&ordinary,to,UINT32_MAX);
}
static XrXirStatus provenance_requirement_match(ProvenanceMatch *c, const XrXirOrigin *origin,
    const XrXirInstruction *from, const XrXirInstruction *to, const XrXirFunction *function) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (to->op != XR_XIR_CALL || to->targets[0] || to->targets[1] || to->type_arguments[0] ||
        to->type_arguments[1] || to->immediate < 0 || (uint64_t)to->immediate >= c->count ||
        !to->args[1] || to->args[0] >= function->operand_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirGeneric *generic = c->source->generics ? &c->source->generics[origin->function] : NULL;
    uint32_t count = generic ? generic->argument_count : 0;
    if (from->type_arguments[0] > count || from->type_arguments[1] > count - from->type_arguments[0])
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceTable *interfaces = c->source->types ? c->source->types->interfaces : NULL;
    if (!interfaces || from->targets[0] >= interfaces->count) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *interface = &interfaces->declarations[from->targets[0]];
    if (from->targets[1] >= interface->method_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceMethod *method = &interface->methods[from->targets[1]];
    uint32_t parent = interface->parameter_count, own = method->own_parameter_count;
    if (parent > 65536 || own > 65536 - parent || from->type_arguments[1] != parent+own)
        return XR_XIR_BAD_STRUCTURE;
    XrXirInterfaceApplication root = {from->targets[0],parent ?
        generic->arguments + from->type_arguments[0] : NULL,parent};
    XrXirInterfaceClosureRequest substitution = {c->source->types,c->destination->types,
        &root,1,origin->arguments,origin->argument_count,0};
    XrXirInterfaceClosure *closure = NULL;
    XrXirStatus status = xr_xir_compile_interface_closure_substitute(c->remaining, &substitution, &closure);
    if (status != XR_XIR_OK) {  return status; }
    const XrXirInterfaceApplication *application = NULL;
    for (uint32_t a = 0; a < xr_xir_interface_closure_application_count(closure); ++a) {


        const XrXirInterfaceApplication *candidate = xr_xir_interface_closure_application(closure,a);
        if (candidate->declaration == root.declaration) { application = candidate; break; }
    }
    if (status == XR_XIR_OK && !application) status = XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK) {
        XrXirModule actual = *c->destination; actual.types = xr_xir_interface_closure_types(closure);
        XrXirProofContext context = {&actual,{XR_XIR_CONTEXT_CLOSED,0,0}};
        XrXirWitnessRequest request = {c->source,
            xr_xir_operand_type(function,function->operands[to->args[0]]),*application,from->targets[1]};
        XrXirWitness witness = {0};
        status = xr_xir_compile_witness_resolve(c->remaining, &context, &request, &witness);
        const XrXirOrigin *target = &c->origins[to->immediate];
        if (status == XR_XIR_OK && (witness.argument_count > 65536 || own > 65536-witness.argument_count ||
            target->function != witness.function || target->argument_count != witness.argument_count+own))
            status = XR_XIR_BAD_STRUCTURE;
        for (uint32_t a = 0; a < witness.argument_count && status == XR_XIR_OK; ++a)
            status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, actual.types, c->destination->types, NULL, 0, witness.arguments[a], target->arguments[a], &c->scratch);
        for (uint32_t a = 0; a < own && status == XR_XIR_OK; ++a)
            status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, c->destination->types, origin->arguments, origin->argument_count, generic->arguments[from->type_arguments[0]+parent+a], target->arguments[witness.argument_count+a], &c->scratch);
        if (status == XR_XIR_OK && own) {
            uint32_t total = parent+own;
            uint64_t bytes = (uint64_t)total*sizeof(XrXirType);
            if (bytes > SIZE_MAX)
                status = XR_XIR_BUDGET;
            else {

                XrXirType *arguments = xir_compile_alloc(c->remaining, (size_t)bytes, &allocation_status);
                if (!arguments) status = allocation_status;
                else {

    if (parent) memcpy(arguments,application->arguments,parent*sizeof(*arguments));
                    memcpy(arguments+parent,target->arguments+witness.argument_count,own*sizeof(*arguments));
                    for (uint32_t a = 0; a < own && status == XR_XIR_OK; ++a) {
                        XrXirConstraintUse use = {c->source,
                            {XR_XIR_CONTEXT_INTERFACE_METHOD,root.declaration,from->targets[1]},parent+a,arguments,total};
                        status = xr_xir_compile_constraints_prove(c->remaining, &context, &use);
                    }
                    xr_compile_resources_free(arguments);
                }

            }
        }
    }
    xr_xir_compile_interface_closure_free(closure);
     return status;
}
/* A call whose source does not name the body that runs: a requirement, or a
 * function chosen by type. */
XR_FUNC XrXirStatus xir_chosen_call_authorized(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t caller, uint32_t instruction, uint32_t callee,
    bool *authorized) {
    if (!module || !authorized || !xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    *authorized = false;
    if (!xir_effect_evidence_is_closed(module)) return XR_XIR_OK;
    const XrXirProvenance *evidence = module->provenance;
    if (!evidence->source || !evidence->origins || evidence->count != module->function_count ||
        !module->functions || caller >= evidence->count || callee >= evidence->count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *source = &evidence->source->module;
    const XrXirOrigin *origin = &evidence->origins[caller];
    if (!source->functions || origin->function >= source->function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *original = &source->functions[origin->function];
    const XrXirFunction *function = &module->functions[caller];
    if (instruction >= original->instruction_count || instruction >= function->instruction_count ||
        !original->instructions || !function->instructions)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *from = &original->instructions[instruction];
    const XrXirInstruction *to = &function->instructions[instruction];
    XrXirCompileContext remaining = *context;
    ProvenanceMatch proof = {.source=source, .destination=module, .origins=evidence->origins,
        .count=evidence->count, .remaining=&remaining, .scratch={remaining.resources,NULL}};
    XrXirStatus status = XR_XIR_OK;
    if ((from->op == XR_XIR_CALL || from->op == XR_XIR_INVOKE || from->op == XR_XIR_FUNCTION_REF) &&
        from->immediate >= 0 && from->immediate <= UINT32_MAX &&
        xir_type_selection_applies(source->declarations, (uint32_t)from->immediate)) {
        status = to->op != from->op || to->immediate != callee ? XR_XIR_BAD_STRUCTURE :
            provenance_call_match(&proof, origin, from, to, UINT32_MAX);
        xr_xir_type_match_scratch_free(&proof.scratch);
        *authorized = status == XR_XIR_OK;
        return status;
    }
    if (from->op != XR_XIR_CALL_REQUIREMENT) return XR_XIR_OK;
    if (to->op != XR_XIR_CALL || to->immediate != callee ||
        to->args[0] != from->args[0] || to->args[1] != from->args[1] || !to->args[1] ||
        to->args[0] >= function->operand_count || !function->operands)
        return XR_XIR_BAD_STRUCTURE;
    XrXirType receiver = xr_xir_operand_type(function,function->operands[to->args[0]]);
    const XrXirTypeNode *node = xr_xir_type_node(module->types,receiver);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL) return XR_XIR_OK;

    status = provenance_requirement_match(&proof,origin,from,to,function);
    xr_xir_type_match_scratch_free(&proof.scratch);
    *authorized = status == XR_XIR_OK;
    return status;
}
static XrXirStatus provenance_name(const XrXirOrigin *origin,
    const XrXirFunction *from, const XrXirFunction *to, bool is_default) {
    if (!to->name || to->name_length < from->name_length) return XR_XIR_BAD_STRUCTURE;


    if (memcmp(from->name, to->name, from->name_length)) return XR_XIR_BAD_STRUCTURE;
    size_t at = from->name_length;
    if (is_default) return at==to->name_length ? XR_XIR_OK:XR_XIR_BAD_STRUCTURE;
    if (origin->argument_count || origin->effect_argument_count) {
        for (uint32_t i = 0; i <= origin->argument_count; ++i) {
            char part[12];
            int n = snprintf(part, sizeof(part), i ? ":%u" : "$%u",
                (unsigned)(i ? origin->arguments[i - 1] : origin->function));
            if (n < 0 || (size_t)n >= sizeof(part) || (size_t)n > to->name_length - at ||
                memcmp(to->name + at, part, (size_t)n)) return XR_XIR_BAD_STRUCTURE;
            at += (size_t)n;
        }
    }
    for (uint32_t a=0;a<origin->effect_argument_count;++a) {
        char part[26];
        int n=snprintf(part,sizeof(part),"@%u:%u",origin->effect_arguments[a].parameter,
            (unsigned)origin->effect_arguments[a].type);
        if (n<0 || (size_t)n>=sizeof(part) || (size_t)n>to->name_length-at ||
            memcmp(to->name+at,part,(size_t)n)) return XR_XIR_BAD_STRUCTURE;

        at+=(size_t)n;
    }
    return at == to->name_length ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}

static XrXirOp provenance_lowered_op(const XrXirTypes *types, const XrXirFunction *function,
    XrXirOp source, const XrXirInstruction *output) {
    if (source == XR_XIR_COPY)
        return xr_xir_type_is_owned(types, output->type) ? XR_XIR_OWNED_RETAIN : XR_XIR_SCALAR_COPY;
    if (source >= XR_XIR_LOCAL_NEW && source <= XR_XIR_LOCAL_WRITE) {
        XrXirType type = output->type;
        if (source == XR_XIR_LOCAL_WRITE) {
            uint32_t receiver = output->args[0];
            if (receiver < function->parameter_count || receiver - function->parameter_count >= function->instruction_count)
                return XR_XIR_OP_COUNT;
            type = function->instructions[receiver - function->parameter_count].type;
        }
        return (XrXirOp)((xr_xir_type_is_owned(types, type) ? XR_XIR_OWNED_LOCAL_NEW : XR_XIR_SCALAR_LOCAL_NEW) +
            source - XR_XIR_LOCAL_NEW);
    }
    return source;
}

static XrXirStatus provenance_json_class_reader(ProvenanceMatch *c, const XrXirOrigin *origin, uint32_t parameter) {
    if (!c->instance->source || parameter >= origin->argument_count || !origin->arguments ||
        !xir_json_constructor_reader_schema(c->source->types, origin->arguments[parameter])) return XR_XIR_UNSUPPORTED;
    const XrXirConstruction *construction = c->instance->source->construction;
    XrXirType type = origin->arguments[parameter];
    XrXirStatus status = XR_XIR_UNSUPPORTED;
    if (xir_json_class_forwarder_result_parameter(c->source, origin->function) == parameter ||
        xir_json_rest_forwarder_parameter(c->source, origin->function) == parameter ||
        (xir_json_class_array_element(c->source->types, type) &&
            xir_json_class_materialized_parameter(c->source, origin->function) == parameter)) {
        status = xir_json_class_reader_prove(c->remaining, c->source, construction,
            type, origin->function, c->control);
        if (status != XR_XIR_UNSUPPORTED) return status;
    }

    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    const XrXirDefaultTable *defaults = c->source->defaults;
    for (uint32_t b = 0; site && defaults && b < defaults->count; ++b) {
        XrXirStatus poll = xir_receive_poll(c->control);
        if (poll != XR_XIR_OK) return poll;
        const XrXirDefaultBinding *binding = &defaults->records[b];
        /* The checked helper keeps the declaration's binder order. */
        if (binding->function != origin->function ||
            (xir_json_class_forwarder_result_parameter(c->source, binding->owner) != parameter &&
             xir_json_rest_forwarder_parameter(c->source, binding->owner) != parameter)) continue;
        status = xir_json_class_reader_prove(c->remaining, c->source, construction, type, binding->owner, c->control);
        if (status == XR_XIR_UNSUPPORTED) continue;
        if (status != XR_XIR_OK) return status;
        /* The canonical parser's own default has the authentic constant body.
         * A user forwarder's default uses the normal Checked helper contract. */
        if (binding->owner != site->caller) return XR_XIR_OK;
        if (binding->ordinal != 1) return XR_XIR_UNSUPPORTED;
        return xir_json_codec_site_default(c->remaining, c->source, site);
    }
    return XR_XIR_UNSUPPORTED;
}

static XrXirStatus provenance_functions_match(ProvenanceMatch *c) {
    for (uint32_t f = 0; f < c->count; ++f) {
        const XrXirOrigin *origin = &c->origins[f];
        if (origin->function >= c->source->function_count ||
            origin->argument_count != (c->source->generics ? c->source->generics[origin->function].parameter_count : 0))
            return XR_XIR_BAD_STRUCTURE;
        XrXirProofContext environment = {c->destination, {XR_XIR_CONTEXT_CLOSED,0,0}};
        for (uint32_t a = 0; a < origin->argument_count; ++a) {
            XrXirConstraintUse use = {c->source, {XR_XIR_CONTEXT_FUNCTION,origin->function,0},
                a, origin->arguments, origin->argument_count};
            bool result = xr_xir_binder_kind(&c->source->generics[origin->function],a) == XR_XIR_BINDER_RESULT_VARIABLE;
            /* Closed substitutions prove the storage domain. Source callers
             * already proved visibility; a callee's template scope must not
             * acquire or reject private concrete declaration access. */
            uint32_t markers=c->source->generics[origin->function].constraints[a].markers & XR_XIR_CONSTRAINT_ERROR;
            XrXirStatus status = result && origin->arguments[a] == XR_XIR_UNIT ? XR_XIR_OK :
                xr_xir_compile_type_constraints(c->remaining, c->destination, f, origin->arguments[a],
                    (XrXirConstraint){.markers=markers});
            if (status == XR_XIR_OK) status = xr_xir_compile_constraints_prove(c->remaining, &environment, &use);
            if (status == XR_XIR_UNSUPPORTED) status = provenance_json_class_reader(c, origin, a);
            if (status != XR_XIR_OK) return status;
        }
        const XrXirFunction *from = &c->source->functions[origin->function], *to = &c->destination->functions[f];
        const XrXirArtifact *owner = c->instance->source;
        const XrXirJsonCodecSite *selector = xir_json_codec_site(owner ? owner->construction : NULL);
        uint32_t json_reader = UINT32_MAX, json_arguments = 0;
        uint32_t operand_count = from->operand_count;
        if (selector && selector->caller == origin->function) {
            if (&owner->module != c->source || origin->argument_count != 1 ||
                selector->instruction >= from->instruction_count) return XR_XIR_BAD_STRUCTURE;
            XrXirStatus status = xir_json_codec_dispatch(c->source, c->destination->types, owner->construction,
                origin->function, selector->instruction, origin->arguments[0], &json_reader, &json_arguments);
            if (status != XR_XIR_OK) return status;
            if (from->instructions[selector->instruction].args[1] == 2 && json_arguments == 1) {
                if (operand_count != 2) return XR_XIR_BAD_STRUCTURE;
                operand_count = 1;
            }
        }
        XrXirStatus error_status=xr_xir_compile_type_substitution_matches_between_scratch(c->remaining,
            c->source->types,c->destination->types,origin->arguments,origin->argument_count,
            from->error_type,to->error_type,&c->scratch);
        if (error_status!=XR_XIR_OK) return error_status;
        bool is_default=false;
        XrXirStatus effect_status=provenance_ordinary_default(origin,&is_default);
        if (effect_status!=XR_XIR_OK) return effect_status;
        c->diagnostic->function = origin->function;
        XrXirStatus name_status = provenance_name(origin, from, to, is_default);
        if (name_status != XR_XIR_OK) return name_status;
        bool native=c->source->declarations &&
            c->source->declarations->functions[origin->function].native_callable;
        bool native_to=c->destination->declarations &&
            c->destination->declarations->functions[f].native_callable;
        if (native || native_to) {
            if (!native || !native_to) return XR_XIR_BAD_STRUCTURE;
            XrXirStatus status=xir_native_callable_verify(c->source,origin->function);
            if (status==XR_XIR_OK) status=xir_native_callable_verify(c->destination,f);
            if (status!=XR_XIR_OK) return status;
        }
        bool package_c = c->source->declarations &&
            (c->source->declarations->functions[origin->function].promises & XR_XIR_FUNCTION_PACKAGE_C);
        if (from->parameter_count != to->parameter_count || from->instruction_count != to->instruction_count ||
            from->block_count != to->block_count || operand_count != to->operand_count ||
            (to->parameter_count && !to->parameters) || (!native && !package_c && (!to->blocks || !to->instructions)) ||
            (to->operand_count && !to->operands))
            return XR_XIR_BAD_STRUCTURE;
        if (c->source->declarations) {
            const XrXirFunctionIdentity *identity = &c->source->declarations->functions[origin->function];
            const XrXirFunctionIdentity *actual = &c->destination->declarations->functions[f];
            if (identity->module != actual->module || (is_default ? identity->exported : 0) != actual->exported ||
                identity->nominal_owner != actual->nominal_owner || identity->member_access != actual->member_access ||
                identity->promises != actual->promises || identity->method_kind != actual->method_kind ||
                identity->test_role != actual->test_role || identity->test_timeout_milliseconds != actual->test_timeout_milliseconds ||
                identity->test_panic_code != actual->test_panic_code ||
                identity->native_callable != actual->native_callable || identity->capture_count != actual->capture_count)
                return XR_XIR_BAD_STRUCTURE;
            /* Captured functions use the type arguments on their own reference. */
            if (!!identity->capture_owner != !!actual->capture_owner || actual->capture_owner > f ||
                (identity->capture_owner &&
                 c->origins[actual->capture_owner - 1].function != identity->capture_owner - 1))
                return XR_XIR_BAD_STRUCTURE;
        }


        for (uint32_t b = 0; b < from->block_count; ++b)
            if (from->blocks[b].first != to->blocks[b].first || from->blocks[b].count != to->blocks[b].count ||
                from->blocks[b].unwind != to->blocks[b].unwind)
                return XR_XIR_BAD_STRUCTURE;
        for (uint32_t o = 0; o < operand_count; ++o)
            if (from->operands[o] != to->operands[o]) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t i = 0; i < from->instruction_count; ++i) {
            const XrXirInstruction *a = &from->instructions[i], *b = &to->instructions[i];
            c->diagnostic->instruction = i;
            XrXirInstruction invocation;
            if (a->op == XR_XIR_INVOKE_JSON_PARSE) {
                if (json_reader == UINT32_MAX || selector->instruction != i ||
                    a->type != (XrXirType)XR_XIR_TYPE_PARAMETER_BASE || a->immediate ||
                    a->type_arguments[0] || a->type_arguments[1]) return XR_XIR_BAD_STRUCTURE;
                invocation = *a;
                invocation.op = XR_XIR_INVOKE;
                invocation.immediate = json_reader;
                invocation.args[1] = json_arguments;
                a = &invocation;
            } else if (a->op == XR_XIR_JSON_DECODE_SCALAR || xr_xir_op_json_materialized_decode(a->op) ||
                a->op == XR_XIR_JSON_PARSE_WITH_REST) {
                if (!owner || &owner->module != c->source || a->immediate || a->targets[0] ||
                    a->targets[1] || a->type_arguments[0] || a->type_arguments[1]) return XR_XIR_BAD_STRUCTURE;
                uint32_t target;
                XrXirStatus status = a->op == XR_XIR_JSON_PARSE_WITH_REST ? xir_json_rest_dispatch(c->source,
                    c->destination->types, owner->construction, origin->function, b->type, &target, c->control) :
                    xr_xir_op_json_materialized_decode(a->op) ?
                    xir_json_materialized_dispatch(c->source, c->destination->types,
                        owner->construction, origin->function, a->op, b->type, &target, c->control) :
                    xir_json_decode_exact_dispatch(c->source, c->destination->types,
                        owner->construction, origin->function, b->type, XR_XIR_JSON_DECODE_SCALAR, &target, c->control);
                if (status != XR_XIR_OK) return status;
                invocation = *a;
                invocation.op = XR_XIR_CALL;
                invocation.immediate = target;
                a = &invocation;
            }
            XrXirOp expected = (a->op == XR_XIR_CALL_REQUIREMENT || a->op == XR_XIR_CALL_DEFAULT) ? XR_XIR_CALL : a->op == XR_XIR_INVOKE_DEFAULT ? XR_XIR_INVOKE : c->destination->stage == XR_XIR_LOWERED ?
                provenance_lowered_op(c->destination->types, to, a->op, b) : a->op;
            if (expected != b->op || (a->op != XR_XIR_INVOKE_DEFAULT &&
                    (a->args[0] != b->args[0] || a->args[1] != b->args[1])) ||
                (a->op != XR_XIR_CALL_REQUIREMENT && a->op != XR_XIR_CALL_DEFAULT &&
                    (a->targets[0] != b->targets[0] || a->targets[1] != b->targets[1]))) return XR_XIR_BAD_STRUCTURE;
            if (a->op == XR_XIR_CALL_DEFAULT || a->op == XR_XIR_INVOKE_DEFAULT) {
                XrXirStatus status=provenance_default_match(c,origin,a,b);
                if(status!=XR_XIR_OK) return status;
            } else if (a->op == XR_XIR_CALL_REQUIREMENT) {
                XrXirStatus status = provenance_requirement_match(c,origin,a,b,to);
                if (status != XR_XIR_OK) return status;
            } else if (xr_xir_op_references_function(a->op) || a->op==XR_XIR_CLASS_METHOD_REF) {
                XrXirStatus status = provenance_call_match(c, origin, a, b,i);
                if (status != XR_XIR_OK) return status;
            } else if (a->op == XR_XIR_ERROR_IS) {
                if (a->type_arguments[0] || a->type_arguments[1] || b->type_arguments[0] || b->type_arguments[1] ||
                    a->immediate < 0 || b->immediate < 0 || (uint64_t) a->immediate > UINT32_MAX ||
                    (uint64_t) b->immediate > UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
                XrXirStatus status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, c->destination->types, origin->arguments, origin->argument_count, (XrXirType) a->immediate, (XrXirType) b->immediate, &c->scratch);
                if (status != XR_XIR_OK) return status;
            } else if (a->immediate != b->immediate || a->type_arguments[0] != b->type_arguments[0] || a->type_arguments[1] != b->type_arguments[1])
                return XR_XIR_BAD_STRUCTURE;

        }
        for (uint32_t t = 0; t < 1 + from->parameter_count + from->instruction_count; ++t) {
            XrXirType expected = !t ? from->result : t <= from->parameter_count ? from->parameters[t - 1] :
                from->instructions[t - from->parameter_count - 1].type;
            XrXirType actual = !t ? to->result : t <= to->parameter_count ? to->parameters[t - 1] :
                to->instructions[t - to->parameter_count - 1].type;
            XrXirStatus status = provenance_type(c,f,expected,actual);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}

static XrXirStatus provenance_bytes( const char *a, uint32_t an,
    const char *b, uint32_t bn) {
    if (an != bn || (an && (!a || !b))) return XR_XIR_BAD_STRUCTURE;


    return an && memcmp(a, b, an) ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
}

static XrXirStatus provenance_nominal_fields(ProvenanceMatch *c,
    const XrXirNominalDeclaration *a, const XrXirNominalDeclaration *b) {
    XrXirStatus allocation_status = XR_XIR_OK;
    uint64_t bytes = (uint64_t)a->parameter_count * sizeof(XrXirType);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    XrXirType *parameters = bytes ? xir_compile_alloc(c->remaining, (size_t)bytes, &allocation_status) : NULL;
    if (bytes && !parameters) return allocation_status;
    for (uint32_t p = 0; p < a->parameter_count; ++p)
        parameters[p] = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + p);
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; f < a->field_count; ++f) {
        const XrXirNominalField *from = &a->fields[f], *to = &b->fields[f];
        if (from->flags != to->flags) { status = XR_XIR_BAD_STRUCTURE; break; }
        status = provenance_bytes( from->name.bytes, from->name.length, to->name.bytes, to->name.length);
        if (status != XR_XIR_OK) break;
        status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, c->destination->types, parameters, a->parameter_count, from->type, to->type, &c->scratch);
        if (status != XR_XIR_OK) break;
    }
    xr_compile_resources_free(parameters);
    return status;
}

static XrXirStatus provenance_variants(
    uint32_t kind, const XrXirNominalVariant *a, uint32_t count,
    uint32_t actual_kind, const XrXirNominalVariant *b, uint32_t actual_count) {
    if (kind != actual_kind || count != actual_count || (count && (!a || !b))) return XR_XIR_BAD_STRUCTURE;


    for (uint32_t i = 0; i < count; ++i) {
        if (a[i].field_begin != b[i].field_begin || a[i].field_count != b[i].field_count) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = provenance_bytes( a[i].name.bytes, a[i].name.length, b[i].name.bytes, b[i].name.length);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
static XrXirStatus provenance_nominal_instances(ProvenanceMatch *c, const XrXirNominalTable *source) {
    const XrXirTypes *types = c->destination->types;


    for (uint32_t n = 0; n < types->count; ++n) {
        const XrXirTypeNode *node = &types->nodes[n];
        if (node->kind != XR_XIR_TYPE_NOMINAL || node->parameter_span) continue;
        if (node->nominal.declaration >= source->count) return XR_XIR_BAD_STRUCTURE;
        const XrXirNominalDeclaration *d = &source->declarations[node->nominal.declaration];
        if (node->nominal.argument_count != d->parameter_count || node->nominal.field_count != d->field_count)
            return XR_XIR_BAD_STRUCTURE;
        XrXirProofContext environment = {c->destination,{XR_XIR_CONTEXT_CLOSED,0,0}};
        for (uint32_t a = 0; a < d->parameter_count; ++a) {
            XrXirConstraintUse use = {c->source,{XR_XIR_CONTEXT_NOMINAL,node->nominal.declaration,0},a,
                node->nominal.arguments,node->nominal.argument_count};
            XrXirStatus status = xr_xir_compile_constraints_prove(c->remaining, &environment, &use);
            if (status != XR_XIR_OK) return status;
        }
        for (uint32_t f = 0; f < d->field_count; ++f) {
            XrXirStatus status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, types, node->nominal.arguments, node->nominal.argument_count, d->fields[f].type, node->nominal.fields[f], &c->scratch);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus provenance_lowered_nominals(ProvenanceMatch *c,
    const XrXirNominalTable *source, const XrXirNominalTable *output) {
    if (output->declarations || (output->count && !output->identities)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t d = 0; d < source->count; ++d) {
        const XrXirNominalDeclaration *a = &source->declarations[d];
        const XrXirNominalIdentity *b = &output->identities[d];
        if (a->flags != b->flags || a->parent!=b->parent) return XR_XIR_BAD_TYPE;

        if (a->native.native_id != b->native.native_id || memcmp(a->native.source_fingerprint,
            b->native.source_fingerprint, sizeof(a->native.source_fingerprint))) return XR_XIR_BAD_TYPE;
        XrXirStatus variants = provenance_variants( a->kind, a->variants, a->variant_count,
            b->kind, b->variants, b->variant_count);
        if (variants != XR_XIR_OK) return variants;
        if (a->exported != b->exported || a->parameter_count != b->arity || a->field_count != b->field_count ||
            (b->field_count && !b->fields)) return XR_XIR_BAD_STRUCTURE;


        XrXirStatus status = provenance_bytes( a->module.bytes, a->module.length, b->module.bytes, b->module.length);
        if (status != XR_XIR_OK) return status;
        status = provenance_bytes( a->name.bytes, a->name.length, b->name.bytes, b->name.length);
        if (status != XR_XIR_OK) return status;
        for (uint32_t f = 0; f < a->field_count; ++f) {
            if (a->fields[f].flags != b->fields[f].flags) return XR_XIR_BAD_STRUCTURE;
            status = provenance_bytes( a->fields[f].name.bytes, a->fields[f].name.length,
                b->fields[f].name.bytes, b->fields[f].name.length);
            if (status != XR_XIR_OK) return status;
        }
    }
    return provenance_nominal_instances(c,source);
}

static XrXirStatus provenance_nominals(ProvenanceMatch *c) {
    const XrXirNominalTable *a = c->source->types ? c->source->types->nominals : NULL;
    const XrXirNominalTable *b = c->destination->types ? c->destination->types->nominals : NULL;
    if (!!a != !!b) return XR_XIR_BAD_STRUCTURE;
    if (!a) return XR_XIR_OK;
    if (a->count != b->count) return XR_XIR_BAD_STRUCTURE;
    if (c->destination->stage == XR_XIR_LOWERED) return provenance_lowered_nominals(c, a, b);
    if (b->identities || (b->count && !b->declarations)) return XR_XIR_BAD_STRUCTURE;


    for (uint32_t d = 0; d < a->count; ++d) {
        const XrXirNominalDeclaration *from = &a->declarations[d], *to = &b->declarations[d];
        if (from->flags != to->flags || from->parent!=to->parent) return XR_XIR_BAD_TYPE;

        if (from->native.native_id != to->native.native_id || memcmp(from->native.source_fingerprint,
            to->native.source_fingerprint, sizeof(from->native.source_fingerprint))) return XR_XIR_BAD_TYPE;
        XrXirStatus variants = provenance_variants( from->kind, from->variants, from->variant_count,
            to->kind, to->variants, to->variant_count);
        if (variants != XR_XIR_OK) return variants;
        if (from->exported != to->exported || from->parameter_count != to->parameter_count ||
            from->field_count != to->field_count || (to->parameter_count && !to->constraints) ||
            (to->field_count && !to->fields)) return XR_XIR_BAD_STRUCTURE;


        XrXirStatus status = provenance_bytes( from->module.bytes, from->module.length,
            to->module.bytes, to->module.length);
        if (status != XR_XIR_OK) return status;
        status = provenance_bytes( from->name.bytes, from->name.length, to->name.bytes, to->name.length);
        if (status != XR_XIR_OK) return status;
        for (uint32_t p = 0; p < from->parameter_count; ++p) {
            if (from->constraints[p].markers != to->constraints[p].markers ||
                to->constraints[p].interfaces || to->constraints[p].interface_count) return XR_XIR_BAD_STRUCTURE;
        }
        status = provenance_nominal_fields(c, from, to);
        if (status != XR_XIR_OK) return status;
    }
    return provenance_nominal_instances(c,a);
}

static bool provenance_ordinary(ProvenanceMatch *c, uint32_t source, uint32_t output) {
    return output < c->count && c->origins[output].function == source && !c->origins[output].argument_count;
}

static XrXirStatus provenance_metadata_step(ProvenanceMatch *c,uint64_t *steps) {
    if(!*steps)return XR_XIR_BUDGET;
    --*steps;return xir_receive_poll(c->control);
}

static XrXirStatus provenance_declarations(ProvenanceMatch *c) {
    const XrXirDeclarations *a = c->source->declarations, *b = c->destination->declarations;
    if (!a) return XR_XIR_OK;
    if (b->implementations || (c->destination->types && c->destination->types->interfaces))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeBindings *source_bindings=&a->type_bindings[XR_XIR_BIND_NOMINAL];
    const XrXirTypeBindings *dest_bindings=&b->type_bindings[XR_XIR_BIND_NOMINAL];
    if (b->type_bindings[XR_XIR_BIND_INTERFACE].count || b->type_bindings[XR_XIR_BIND_INTERFACE].rows ||
        source_bindings->count!=dest_bindings->count || (source_bindings->count &&
            (!source_bindings->rows || !dest_bindings->rows))) return XR_XIR_BAD_STRUCTURE;
    uint64_t steps=c->remaining->limits.instructions;
    for (uint32_t i=0;i<source_bindings->count;++i) {
        XrXirStatus step=provenance_metadata_step(c,&steps);
        if (step!=XR_XIR_OK) return step;
        const XrXirTypeBinding *x=&source_bindings->rows[i], *y=&dest_bindings->rows[i];
        if (x->module!=y->module || x->from!=y->from || x->owner!=y->owner || x->declaration!=y->declaration ||
            x->role!=y->role || x->name!=y->name || x->selector!=y->selector || x->upstream!=y->upstream)
            return XR_XIR_BAD_STRUCTURE;
    }
    if (a->module_count != b->module_count || a->literal_count != b->literal_count ||
        a->slot_count != b->slot_count || a->root_module != b->root_module ||
        !b->modules || (b->literal_count && !b->literals) || (b->slot_count && !b->slots) ||
        !provenance_ordinary(c, a->entry_function, b->entry_function)) return XR_XIR_BAD_STRUCTURE;


    for (uint32_t m = 0; m < a->module_count; ++m) {
        const XrXirSourceModule *from = &a->modules[m], *to = &b->modules[m];
        if (from->lexical_scope != to->lexical_scope || from->storage!=to->storage || from->dependency_count != to->dependency_count ||
            (to->dependency_count && !to->dependencies) ||
            !provenance_ordinary(c, from->initializer, to->initializer)) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = provenance_bytes( from->name, from->name_length, to->name, to->name_length);
        if (status != XR_XIR_OK) return status;


        for (uint32_t d = 0; d < from->dependency_count; ++d)
            if (from->dependencies[d] != to->dependencies[d]) return XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t l = 0; l < a->literal_count; ++l) {
        XrXirStatus status = provenance_bytes( a->literals[l].bytes, a->literals[l].length,
            b->literals[l].bytes, b->literals[l].length);
        if (status != XR_XIR_OK) return status;
    }
    for (uint32_t s = 0; s < a->slot_count; ++s) {
        if (a->slots[s].module != b->slots[s].module || a->slots[s].mutable != b->slots[s].mutable)
            return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = xr_xir_compile_type_substitution_matches_between_scratch(c->remaining, c->source->types, c->destination->types, NULL, 0, a->slots[s].type, b->slots[s].type, &c->scratch);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

/* The ordinal table belongs to this one receiving operation. Hashes choose
 * buckets only; the complete current key still decides every duplicate. */
static XrXirStatus provenance_origin_hash(ProvenanceMatch *c,uint32_t f,uint32_t *output) {
    if (!c || !xir_compile_context_valid(c->remaining) || !c->source || !c->destination ||
        !c->origins || !output || f>=c->count ||
        (c->destination->declarations && !c->destination->declarations->functions))
        return XR_XIR_BAD_STRUCTURE;
    const XrXirOrigin *origin=&c->origins[f];
    if (origin->function>=c->source->function_count ||
        !!origin->arguments!=!!origin->argument_count ||
        (origin->effect_argument_count && !origin->effect_arguments) ||
        origin->argument_count!=(c->source->generics?
            c->source->generics[origin->function].parameter_count:0)) return XR_XIR_BAD_STRUCTURE;
    /* Scalar identity reads and the actual write are charged here.
     * Variable vector loops charge their own element work. */

    uint32_t hash=UINT32_C(2166136261);
    hash=(hash^origin->function)*UINT32_C(16777619);
    hash=(hash^origin->argument_count)*UINT32_C(16777619);
    hash=(hash^origin->effect_argument_count)*UINT32_C(16777619);
    uint32_t captures=c->destination->declarations?
        c->destination->declarations->functions[f].capture_owner:0;
    hash=(hash^captures)*UINT32_C(16777619);
    for (uint32_t a=0;a<origin->argument_count;++a) {

        hash=(hash^origin->arguments[a])*UINT32_C(16777619);
    }
    for (uint32_t a=0;a<origin->effect_argument_count;++a) {

        hash=(hash^origin->effect_arguments[a].parameter)*UINT32_C(16777619);
        hash=(hash^origin->effect_arguments[a].type)*UINT32_C(16777619);
    }
    *output=hash;return XR_XIR_OK;
}

static XrXirStatus provenance_origin_equal(ProvenanceMatch *c,uint32_t f,uint32_t prior,bool *output) {
    if (!output || f>=c->count || prior>=f) return XR_XIR_BAD_STRUCTURE;
    const XrXirOrigin *a=&c->origins[f],*b=&c->origins[prior];

    *output=false;
    if (a->function!=b->function || a->argument_count!=b->argument_count ||
        a->effect_argument_count!=b->effect_argument_count ||
        (c->destination->declarations &&
            c->destination->declarations->functions[f].capture_owner!=
            c->destination->declarations->functions[prior].capture_owner)) return XR_XIR_OK;
    for (uint32_t v=0;v<a->argument_count;++v) {

        if (a->arguments[v]!=b->arguments[v]) return XR_XIR_OK;
    }
    for (uint32_t v=0;v<a->effect_argument_count;++v) {

        if (a->effect_arguments[v].parameter!=b->effect_arguments[v].parameter ||
            a->effect_arguments[v].type!=b->effect_arguments[v].type) return XR_XIR_OK;
    }

    *output=true;return XR_XIR_OK;
}

/* Insert in discovery order, so an equal key rejects at the same current
 * origin as the former pair scan. Even a full collision chain is bounded. */
static XrXirStatus provenance_origin_insert(ProvenanceMatch *c,uint32_t *index,uint32_t f) {
    if (!index || !c || !c->count || f>=c->count) return XR_XIR_BAD_STRUCTURE;
    uint32_t hash=0;XrXirStatus status=provenance_origin_hash(c,f,&hash);
    if (status!=XR_XIR_OK) return status;

    uint32_t slot=hash%c->count;
    for (uint32_t probe=0;probe<c->count;++probe) {

        uint32_t prior=index[slot];
        if (prior==UINT32_MAX) {

            index[slot]=f;return XR_XIR_OK;
        }
        bool same=false;status=provenance_origin_equal(c,f,prior,&same);
        if (status!=XR_XIR_OK) return status;
        if (same) return XR_XIR_BAD_STRUCTURE;

        slot=slot==c->count-1?0:slot+1;
    }
    return XR_XIR_BAD_STRUCTURE;
}

/* Signature/body correspondence and nominal catalogs are already independent
 * priors. A metadata edge must still select the Source's actual witness pair
 * with exactly the closed subject's substitutions before it can be reachable. */
static XrXirStatus provenance_hashable(ProvenanceMatch *c) {
    const XrXirDeclarations *from=c->source->declarations,*to=c->destination->declarations;
    if(!to || !to->hashable_witness_count)return XR_XIR_OK;
    if(!from || !from->hashable_witnesses)return XR_XIR_BAD_STRUCTURE;
    uint64_t steps=c->remaining->limits.instructions;
    for(uint32_t i=0;i<to->hashable_witness_count;++i) {
        XrXirStatus step=provenance_metadata_step(c,&steps);if(step!=XR_XIR_OK)return step;
        const XrXirHashableWitness *row=&to->hashable_witnesses[i];
        const XrXirTypeNode *node=xr_xir_type_node(c->destination->types,row->nominal_type);
        if(!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->parameter_span ||
            row->equals_function>=c->count || row->hash_function>=c->count)return XR_XIR_BAD_STRUCTURE;
        const XrXirOrigin *equals=&c->origins[row->equals_function],*hash=&c->origins[row->hash_function];
        uint32_t lo=0,hi=from->hashable_witness_count;
        while(lo<hi) {
            step=provenance_metadata_step(c,&steps);if(step!=XR_XIR_OK)return step;
            uint32_t mid=lo+(hi-lo)/2;
            const XrXirTypeNode *n=xr_xir_type_node(c->source->types,from->hashable_witnesses[mid].nominal_type);
            if(n->nominal.declaration<node->nominal.declaration)lo=mid+1;else hi=mid;
        }
        bool found=false;
        for(;lo<from->hashable_witness_count;++lo) {
            step=provenance_metadata_step(c,&steps);if(step!=XR_XIR_OK)return step;
            const XrXirHashableWitness *raw=&from->hashable_witnesses[lo];
            const XrXirTypeNode *n=xr_xir_type_node(c->source->types,raw->nominal_type);
            if(n->nominal.declaration!=node->nominal.declaration)break;
            if(raw->equals_function!=equals->function || raw->hash_function!=hash->function)continue;
            uint32_t count=n->parameter_span?node->nominal.argument_count:0;
            if(equals->argument_count!=count || hash->argument_count!=count)return XR_XIR_BAD_STRUCTURE;
            for(uint32_t a=0;a<count;++a) {
                step=provenance_metadata_step(c,&steps);if(step!=XR_XIR_OK)return step;
                if(equals->arguments[a]!=node->nominal.arguments[a] || hash->arguments[a]!=node->nominal.arguments[a])
                    return XR_XIR_BAD_STRUCTURE;
            }
            XirTypeMatchRead request={c->source->types,c->destination->types,equals->arguments,count,
                raw->nominal_type,row->nominal_type,NULL};
            XrXirStatus status=xir_type_match_read_controlled(c->remaining,&request,c->control,NULL,NULL);
            if(status!=XR_XIR_OK)return status;
            found=true;break;
        }
        if(!found)return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus provenance_reachable(ProvenanceMatch *c) {
    XrXirStatus allocation_status = XR_XIR_OK;
    uint64_t bytes = (uint64_t)c->count * (2*sizeof(uint32_t) + 1) + c->source->function_count;
    if (bytes > SIZE_MAX)
        return XR_XIR_BUDGET;


    uint32_t *queue = xir_compile_alloc(c->remaining, (size_t)bytes, &allocation_status);
    if (!queue) return allocation_status;
    uint32_t *index=queue+c->count;
    uint8_t *seen = (uint8_t *)(index+c->count), *roots = seen + c->count;

    memset(seen, 0, (size_t)c->count + c->source->function_count);

    memset(index,0xff,(size_t)c->count*sizeof(*index));
    uint32_t tail = 0;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t f = 0; f < c->count; ++f) {
        const XrXirOrigin *origin = &c->origins[f];
        bool is_default=false;
        status=provenance_ordinary_default(origin,&is_default);
        if (status!=XR_XIR_OK) goto done;
        if (is_default) {
            if (roots[origin->function]) { status = XR_XIR_BAD_STRUCTURE; goto done; }
            roots[origin->function] = 1; seen[f] = 1; queue[tail++] = f;
        }
        status=provenance_origin_insert(c,index,f);
        if (status!=XR_XIR_OK) goto done;
    }
    for (uint32_t f = 0; f < c->source->function_count; ++f) {
        if ((!c->source->generics || !c->source->generics[f].parameter_count) && !roots[f]) {
            status = XR_XIR_BAD_STRUCTURE; goto done;
        }
    }
    if(c->destination->declarations) {
        const XrXirDeclarations *d=c->destination->declarations;
        uint64_t steps=c->remaining->limits.instructions;
        for(uint32_t i=0;i<d->hashable_witness_count;++i) {
            status=provenance_metadata_step(c,&steps);if(status!=XR_XIR_OK)goto done;
            uint32_t targets[2]={d->hashable_witnesses[i].equals_function,d->hashable_witnesses[i].hash_function};
            for(uint32_t a=0;a<2;++a) {
                uint32_t target=targets[a];
                if(target>=c->count){status=XR_XIR_BAD_STRUCTURE;goto done;}
                if(!seen[target]){seen[target]=1;queue[tail++]=target;}
            }
        }
    }
    for (uint32_t head = 0; head < tail; ++head) {
        const XrXirFunction *function = &c->destination->functions[queue[head]];


        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (!xr_xir_op_references_function(op->op) && op->op!=XR_XIR_CLASS_METHOD_REF) continue;
            if (op->immediate < 0 || (uint64_t)op->immediate >= c->count) {
                status = XR_XIR_BAD_STRUCTURE; goto done;
            }
            uint32_t target = (uint32_t)op->immediate;
            if (!seen[target]) { seen[target] = 1; queue[tail++] = target; }
        }
    }
    if (tail != c->count) status = XR_XIR_BAD_STRUCTURE;
done:
    xr_compile_resources_free(queue);
    return status;
}

static XrXirStatus provenance_match(ProvenanceMatch *match) {
    XrXirStatus status=provenance_nominals(match);
    if (status==XR_XIR_OK) status=provenance_functions_match(match);
    if (status==XR_XIR_OK) status=provenance_declarations(match);
    if (status==XR_XIR_OK) status=provenance_hashable(match);
    if (status==XR_XIR_OK) status=provenance_reachable(match);
    if (status==XR_XIR_OK) status=provenance_evaluation_root(match);
    return status;
}


static XrXirStatus provenance_functions_match_owned(const XrXirCompileContext *compile_context,
    const XrXirModule *source, const XrXirModule *destination, const XrXirProvenance *instance,
    XrXirDiagnostic *diagnostic,XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    XrXirDiagnostic location = {XR_XIR_OK, UINT32_MAX, UINT32_MAX, UINT32_MAX, XR_XIR_DIAGNOSTIC_NONE, 0};
    XrXirStatus status = XR_XIR_OK;
    const XrXirOrigin *origins = instance ? instance->origins : NULL;
    if (!instance || !xir_effect_kind_is_closed(instance->kind) ||
        !destination || instance->count != destination->function_count ||
        !source || !origins || !remaining || !source->functions ||
        !destination->functions || !destination->function_count || destination->generics || destination->defaults ||
        (!!source->declarations != !!destination->declarations) ||
        (destination->declarations && !destination->declarations->functions))
        status = XR_XIR_BAD_STRUCTURE;
    else if (source->stage != XR_XIR_CHECKED ||
        (destination->stage != XR_XIR_CHECKED && destination->stage != XR_XIR_LOWERED))
        status = XR_XIR_BAD_STAGE;
    else {

        for (uint32_t f = 0; f < destination->function_count; ++f) {
            const XrXirOrigin *origin = &origins[f];
            if (origin->function >= source->function_count ||
                (!!origin->arguments != !!origin->argument_count) ||
                origin->argument_count != (source->generics ? source->generics[origin->function].parameter_count : 0)) {
                status = XR_XIR_BAD_STRUCTURE; break;
            }
        }
        if (status==XR_XIR_OK && (instance->bindings || instance->binding_count)) status=XR_XIR_BAD_STRUCTURE;
        if (status == XR_XIR_OK) {
            ProvenanceMatch context = {source, destination, origins, destination->function_count, remaining, &location,
                {remaining->resources, NULL}, instance,control};
            status = provenance_match(&context);
            xr_xir_type_match_scratch_free(&context.scratch);
        }
    }
    location.status = status;
    if (diagnostic) *diagnostic = location;
    return status;
}

XrXirStatus xr_xir_compile_provenance_functions_match(const XrXirCompileContext *context,
    const XrXirModule *source, const XrXirModule *destination, const XrXirProvenance *instance,
    XrXirDiagnostic *diagnostic) {
    return provenance_functions_match_owned(context,source,destination,instance,diagnostic,NULL);
}

/* Raw verification creates and retires its fresh Source derivation.
 * The unique producer may borrow this call's existing owner, but full current
 * Source, permissions and destination correspondence still run every time. */
XR_FUNC XrXirStatus xr_xir_compile_provenance_verify(const XrXirCompileContext *context,
    const XrXirModule *destination, const XrXirProvenance *instance,
    const XrXirEffects *source_effects,XrCompileRequestControl *control,XrXirDiagnostic *diagnostic) {
    if (!xir_compile_context_valid(context) || !instance ||
        !xir_effect_kind_is_closed(instance->kind) || !instance->source) {
        if (diagnostic) *diagnostic=(XrXirDiagnostic){XR_XIR_BAD_STRUCTURE,
            UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0};
        return XR_XIR_BAD_STRUCTURE;
    }
    const XrXirArtifact *source=instance->source;
    bool templated=source->module.provenance &&
        source->module.provenance->kind==XR_XIR_EVIDENCE_TEMPLATE;
    XrXirEffects *effects=NULL;
    XrXirStatus status=source_effects && !source->module.provenance ?
        xir_compile_verify_raw_source_effects_input(context,(XirEffectInput){&source->module,source->construction,control},source_effects,diagnostic) : source_effects ?
        xir_compile_verify_source_effects_input(context,(XirEffectInput){&source->module,source->construction,control},source_effects,diagnostic) :
        templated ? xir_compile_verify_owned_effects_input(context,(XirEffectInput){&source->module,source->construction,control},&effects,diagnostic) :
        xir_compile_verify_effects_input(context,(XirEffectInput){&source->module,source->construction,control},NULL,diagnostic);
    if (status==XR_XIR_OK)
        status=provenance_functions_match_owned(context,&source->module,destination,instance,diagnostic,control);
    xr_xir_compile_effects_free(effects);
    return status;
}
