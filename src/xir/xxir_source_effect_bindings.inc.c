/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_effect_bindings.inc.c - Actual argument identities before loss
 *
 * KEY CONCEPT:
 *   A real argument COPY preserves its input identity. Complete shared checking
 *   authenticates its consuming edge and derives whether that role is variable.
 */
/* The role is recorded on this real producer. A fixed Fn8 input remains Fn8;
 * this helper never follows a weakening opcode or resolves a target body. */
static bool source_effect_argument_bound(SourceContext *ctx, SourceValue value,
    XrXirType declared, bool *present) {
    *present = false;
    const XrXirFunction *function = &ctx->functions[ctx->function];
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (value.id < function->parameter_count || value.id - function->parameter_count >= body->count)
        return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    SourceInstructionRecipe *producer = &body->recipes[value.id - function->parameter_count];
    if (producer->note.argument == XR_XIR_UNIT) return true;
    if (producer->instruction.op != XR_XIR_COPY || producer->instruction.type != value.type)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"callback argument lost its actual COPY producer");
    XrXirTypedConversionInput input={.actual=value.type,.expected=declared,.has_expected=true,.argument=XR_XIR_TYPED_ARGUMENT_BOUND};
    XrXirTypedConversionContext context={.compile=&ctx->compile,.types=&ctx->types,.control=ctx->request};
    XrXirTypedConversion conversion={0};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_conversion_check(&context,&input,&conversion,&reason);
    if(status==XR_XIR_OK && conversion.argument!=XR_XIR_TYPED_ARGUMENT_BOUND)status=XR_XIR_BAD_TYPE;
    if (status != XR_XIR_OK) return source_fail(ctx,NULL,status,
        "callback argument no longer satisfies the final declaration shape");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    producer->note.argument = conversion.declared_bound;
    *present = true; return true;
}

static uint32_t source_effect_value_mode(const XrXirInstruction *op, const SourceValueNote *note) {
    if (op->op == XR_XIR_FUNCTION_WEAKEN)
        return xr_xir_weaken_forgets(op->op, op->immediate) ? XR_XIR_EFFECT_VALUE_FIXED : XR_XIR_EFFECT_VALUE_PROPAGATE;
    if (op->op == XR_XIR_FUNCTION_REF || op->op==XR_XIR_CLASS_METHOD_REF) return XR_XIR_EFFECT_VALUE_AUTHENTIC_REF;
    if (op->op == XR_XIR_COPY && note && note->argument != XR_XIR_UNIT) return XR_XIR_EFFECT_VALUE_CALL_BIND;
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_PHI:
    case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN:
        return XR_XIR_EFFECT_VALUE_PROPAGATE;
    default: return 0;
    }
}

/* A copy that became a conversion has the record of a conversion. */
static bool source_effect_value_refresh(SourceContext *ctx, uint32_t f, uint32_t i) {
    SourceFunction *body = &ctx->bodies[f];
    const XrXirFunctionEffectContract *contract = &ctx->effect_evidence->contracts[f];
    if (contract->values != (contract->value_count ? body->effect_values : NULL))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"prepared effect value storage changed shape");
    uint32_t first = 0, last = contract->value_count;
    while (first < last) {
        uint32_t middle = first + (last - first) / 2;
        if (body->effect_values[middle].instruction < i) first = middle + 1;
        else last = middle;
    }
    if (first == contract->value_count || body->effect_values[first].instruction != i)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"prepared callable producer lost its effect record");
    const XrXirInstruction *op = &ctx->functions[f].instructions[i];
    body->effect_values[first] = (XrXirEffectValue){i,source_effect_value_mode(op,NULL),op->type};
    return true;
}

static bool source_effect_records(SourceContext *ctx, uint32_t f, bool prepare) {
    SourceFunction *body = &ctx->bodies[f];
    const XrXirFunction *function = &ctx->functions[f];
    uint32_t values = 0, bindings = 0;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirInstruction *op = &function->instructions[i];
        const SourceValueNote *note = body->value_notes ? &body->value_notes[i] : NULL;
        uint32_t mode = source_effect_value_mode(op,note);
        if (mode && xr_xir_callable_signature(&ctx->types,op->type)) {
            if (!prepare) {
                if (values >= body->effect_value_capacity)
                    return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"effect value storage changed shape");
                body->effect_values[values] = (XrXirEffectValue){i,mode,
                    mode == XR_XIR_EFFECT_VALUE_CALL_BIND ? note->argument : op->type};
            }
            ++values;
        }
    }
    /* Grouping by the actual opcode family makes the serialized record order
     * canonical without a second mutable sorting buffer. */
    for (uint32_t family = XR_XIR_EFFECT_BINDING_DIRECT;
        family <= XR_XIR_EFFECT_BINDING_REQUIREMENT; ++family) {
      for (uint32_t i = 0; i < function->instruction_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirInstruction *op = &function->instructions[i];
        uint32_t actual_family = op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE ||
            op->op == XR_XIR_GENERATOR_NEW ?
            XR_XIR_EFFECT_BINDING_DIRECT : op->op == XR_XIR_FUNCTION_REF ?
            XR_XIR_EFFECT_BINDING_CAPTURE : xr_xir_op_is_requirement(op->op) ?
            XR_XIR_EFFECT_BINDING_REQUIREMENT : 0;
        if (actual_family != family || !body->value_notes) continue;
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            uint32_t value = function->operands[op->args[0] + p];
            if (value < function->parameter_count || value - function->parameter_count >= function->instruction_count)
                continue;
            if (body->value_notes[value - function->parameter_count].argument == XR_XIR_UNIT) continue;
            if (!prepare) {
                if (bindings >= body->effect_binding_capacity)
                    return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"effect binding storage changed shape");
                body->effect_bindings[bindings] = (XrXirEffectCallBinding){family,i,p,value};
            }
            if (bindings == UINT32_MAX) return source_fail(ctx,NULL,XR_XIR_BUDGET,"effect binding count exhausted");
            ++bindings;
        }
      }
    }
    if (prepare) {
        body->effect_value_capacity = values; body->effect_binding_capacity = bindings;
        body->effect_values = values ? source_alloc(ctx,values,sizeof(*body->effect_values)) : NULL;
        body->effect_bindings = bindings ? source_alloc(ctx,bindings,sizeof(*body->effect_bindings)) : NULL;
        if ((values && !body->effect_values) || (bindings && !body->effect_bindings)) return false;
    } else {
        XrXirFunctionEffectContract *contract = &ctx->effect_evidence->contracts[f];
        contract->value_count = values; contract->values = values ? body->effect_values : NULL;
        contract->binding_count = bindings; contract->bindings = bindings ? body->effect_bindings : NULL;
    }
    return true;
}

static bool source_effect_prepare(SourceContext *ctx) {
    if (ctx->effect_evidence) return true;
    XrXirProvenance *evidence = source_alloc(ctx,1,sizeof(*evidence));
    if (!evidence) return false;
    evidence->kind = XR_XIR_EVIDENCE_TEMPLATE; evidence->contract_count = ctx->function_count;
    evidence->contracts = source_alloc(ctx,ctx->function_count,sizeof(*evidence->contracts));
    if (!evidence->contracts) return false;
    ctx->effect_evidence = evidence;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceFunction *body = &ctx->bodies[f];
        const XrXirFunction *function = &ctx->functions[f];
        XrXirFunctionEffectContract *contract = &evidence->contracts[f];
        if (body->library_effect) {
            if (!body->checked_library ||
                body->library_effect->parameter_count != function->parameter_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"imported effect parameters changed shape");
            if (!source_copy_bytes(ctx,NULL,contract,body->library_effect,sizeof(*contract))) return false;
            continue;
        }
        if ((uint64_t)function->parameter_count + function->instruction_count > UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"effect term capacity exhausted");
        body->effect_parameters = function->parameter_count ?
            source_alloc(ctx,function->parameter_count,sizeof(*body->effect_parameters)) : NULL;
        if (function->parameter_count && !body->effect_parameters) return false;
        contract->parameter_count = function->parameter_count; contract->parameters = body->effect_parameters;
        for (uint32_t p = 0; p < function->parameter_count; ++p) {
            body->effect_parameters[p] = (XrXirEffectParameter){
                xr_xir_callable_signature(&ctx->types,function->parameters[p]) &&
                    !xr_xir_type_is_c_callable(&ctx->types,function->parameters[p]) &&
                    !xr_xir_function_parameter_escaping(function,p) ?
                    XR_XIR_EFFECT_PARAMETER_VARIABLE : XR_XIR_EFFECT_PARAMETER_FIXED};
        }
        if (!source_effect_records(ctx,f,true) || !source_effect_records(ctx,f,false)) return false;
    }
    return true;
}

static bool source_effect_fixed_arguments(SourceContext *ctx,
    const XrXirEffects *effects, uint32_t f) {
    XrXirFunctionEffectContract *contract = &ctx->effect_evidence->contracts[f];
    const XrXirFunction *function = &ctx->functions[f];
    uint32_t retained=0;
    for (uint32_t b = 0; b < contract->binding_count; ++b) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        XrXirEffectCallBinding binding = contract->bindings[b];
        if (binding.family != XR_XIR_EFFECT_BINDING_DIRECT &&
            binding.family != XR_XIR_EFFECT_BINDING_CAPTURE) {
            ctx->bodies[f].effect_bindings[retained++]=binding;continue;
        }
        const XrXirInstruction *call = &function->instructions[binding.instruction];
        const XrXirFunctionEffectContract *callee = xir_effects_contract(effects,(uint32_t)call->immediate);
        if (!callee || binding.parameter >= callee->parameter_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"callback lost its prepared callee parameter");
        if (xir_effect_parameter_identity(ctx->functions[call->immediate].parameters[binding.parameter],
            (XrXirEffectParameterKind)callee->parameters[binding.parameter].kind)) {
            ctx->bodies[f].effect_bindings[retained++]=binding;continue;
        }
        uint32_t i = binding.value - function->parameter_count;
        XrXirType *declared = &ctx->bodies[f].value_notes[i].argument;
        XrXirInstruction *copy = (XrXirInstruction *)function->instructions + i;
        if (*declared == XR_XIR_UNIT || copy->op != XR_XIR_COPY)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"fixed callback lost its actual argument COPY");
        XrXirType actual = xr_xir_operand_type(function,copy->args[0]);
        XrXirStatus status = xr_xir_compile_callable_weakening(&ctx->compile,
            &ctx->types,actual,*declared);
        if (status != XR_XIR_OK) return source_fail(ctx,NULL,status,"fixed callback requires its declared bound");
        copy->op = XR_XIR_FUNCTION_WEAKEN; copy->type = *declared; *declared = XR_XIR_UNIT;
        if (!source_effect_value_refresh(ctx,f,i)) return false;
    }
    contract->binding_count=retained;
    contract->bindings=retained?ctx->bodies[f].effect_bindings:NULL;
    return true;
}

/* Imported metadata is independently derived again. A mismatch fails;
 * Source recipes must never rewrite an authenticated library contract. */
static bool source_effect_library_match(SourceContext *ctx,
    const XrXirEffects *effects, uint32_t function) {
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    const XrXirFunctionEffectContract *stored = ctx->bodies[function].library_effect;
    const XrXirFunctionEffectContract *derived = xir_effects_contract(effects,function);
    if (!derived || derived->parameter_count != stored->parameter_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"imported effect parameters changed shape");
    for (uint32_t p = 0; p < derived->parameter_count; ++p) {
        if (derived->parameters[p].kind != stored->parameters[p].kind)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"imported effect parameter facts do not match");
    }
    return true;
}

static XrXirStatus source_effect_bindings_prepare(void *opaque, const XrXirEffects *effects) {
    SourceContext *ctx = opaque;
    for (uint32_t f = 0; ctx->effect_evidence && f < ctx->function_count; ++f)
        if (!(ctx->bodies[f].library_effect ? source_effect_library_match(ctx,effects,f) :
                source_effect_fixed_arguments(ctx,effects,f))) return ctx->diagnostic.status;
    return XR_XIR_OK;
}
