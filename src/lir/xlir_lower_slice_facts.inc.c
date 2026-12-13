/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_slice_facts.inc.c - Relocate the completed Artifact's loan summary
 */
static bool lower_slice_effect_kind(XirModuleEffectTermKind source, XrLirSliceEffectKind *output) {
    switch (source) {
    case XIR_MODULE_EFFECT_SLOT: *output=XR_LIR_SLICE_EFFECT_SLOT; return true;
    case XIR_MODULE_EFFECT_CALLBACK: *output=XR_LIR_SLICE_EFFECT_CALLBACK; return true;
    case XIR_MODULE_EFFECT_CAPTURE: *output=XR_LIR_SLICE_EFFECT_CAPTURE; return true;
    case XIR_MODULE_EFFECT_UNKNOWN: *output=XR_LIR_SLICE_EFFECT_UNKNOWN; return true;
    case XIR_MODULE_EFFECT_FIELD: *output=XR_LIR_SLICE_EFFECT_FIELD; return true;
    case XIR_MODULE_EFFECT_PARAMETER: *output=XR_LIR_SLICE_EFFECT_PARAMETER; return true;
    default: return false;
    }
}
static bool lower_slice_effect_span(Lower *c, XirModuleEffectExportView source,
    XirModuleEffectSpan span, XrLirSliceEffectSpan *output, XrLirSliceEffect *terms, size_t *used,
    bool storage_access) {
    if (span.first > source.term_count || span.count > source.term_count - span.first)
        return lower_unsupported(c,"Slice effect span has no completed source");
    const XrXirDeclarations *d = c->source->declarations;
    size_t first = *used;
    for (size_t n = 0; n < span.count; ++n) {
        XirModuleEffectTerm from = source.terms[span.first + n]; XrLirSliceEffect term;
        if (!lower_slice_effect_kind(from.kind,&term.kind))
            return lower_unsupported(c,"Slice effect lost its symbolic kind");
        term.identity = from.identity;
        if (term.kind == XR_LIR_SLICE_EFFECT_SLOT) {
            if (from.identity >= source.slot_count || !c->state_slots ||
                source.slots[from.identity].module != d->slots[from.identity].module)
                return lower_unsupported(c,"Slice effect slot has no receiving storage");
            if (c->state_slots[from.identity] == UINT32_MAX) {
                /* The root reads its verified local Task or Iterator directly from its
                 * producer. Its access has no physical module storage to borrow. */
                if (storage_access && source.slots[from.identity].module == d->root_module &&
                    c->function == d->modules[d->root_module].initializer && c->script_locals &&
                    c->script_locals[from.identity] && c->script_locals[from.identity] != UINT32_MAX)
                    continue;
                return lower_unsupported(c,"Slice effect slot has no receiving storage");
            }
            term.identity = c->state_slots[from.identity];
        }
        terms[(*used)++] = term;
    }
    output->count = *used - first;
    output->first = output->count ? first : 0;
    return true;
}
static bool lower_slice_effects_receive(Lower *c, XirModuleEffectExportView source) {
    if (source.function_count != c->source->function_count || source.slot_count != c->source->declarations->slot_count)
        return lower_unsupported(c,"Slice effects differ from the lowered Artifact");
    size_t extent = (size_t)c->module->function_count + 1, capacity = 0, loans = 0;
    if (extent <= c->module->function_count) return lower_unsupported(c,"Slice function summary extent");
    for (uint32_t n = 0; n < source.function_count; ++n) if (c->active[n]) {
        const XirModuleEffectFunction *row = &source.functions[n];
        if (row->callback_loans.first>source.callback_loan_count ||
            row->callback_loans.count>source.callback_loan_count-row->callback_loans.first ||
            row->callback_loans.count>SIZE_MAX-loans)
            return lower_unsupported(c,"Slice callback loan summary extent");
        loans+=row->callback_loans.count;
        const XirModuleEffectSpan spans[] = {row->access,row->write,row->result_origin};
        for (size_t s = 0; s < sizeof(spans)/sizeof(*spans); ++s) {
            if (spans[s].count > SIZE_MAX - capacity) return lower_unsupported(c,"Slice summary term extent");
            capacity += spans[s].count;
        }
    }
    if (loans && !source.callback_loans)
        return lower_unsupported(c,"Slice callback loan directory is unavailable");
    if (loans && !source.callback_loans_complete)
        return lower_unsupported(c,"Slice callback loan protocol is not closed");
    XrLirSliceFunctionFact *rows = lower_alloc(c,extent,sizeof(*rows));
    XrLirSliceEffect *terms = capacity ? lower_alloc(c,capacity,sizeof(*terms)) : NULL;
    XrLirSliceCallbackLoan *relations=loans ? lower_alloc(c,loans,sizeof(*relations)) : NULL;
    if (!rows || (capacity && !terms) || (loans && !relations)) {
        xr_free(rows); xr_free(terms); xr_free(relations); return false;
    }
    size_t used = 0, borrowed = 0; bool good = true;
    for (uint32_t n = 0; n < source.function_count && good; ++n) if (c->active[n]) {
        c->function = n; const XrXirFunction *function = &c->source->functions[n];
        const XirModuleEffectFunction *from = &source.functions[n];
        uint32_t target = c->functions[n].id;
        if (!target || from->parameter_count != function->parameter_count ||
            from->module != c->source->declarations->functions[n].module ||
            from->capture_count != c->source->declarations->functions[n].capture_count) {
            good = lower_unsupported(c,"Slice summary parameter relocation differs"); break;
        }
        XrLirSliceFunctionFact row = {.function=target,
            .parameter_count=c->module->functions[target - 1].parameter_count,
            .result_parameter=UINT32_MAX,.available=source.module_access_complete};
        good = lower_slice_effect_span(c,source,from->access,&row.access,terms,&used,true) &&
            lower_slice_effect_span(c,source,from->write,&row.write,terms,&used,true) &&
            lower_slice_effect_span(c,source,from->result_origin,&row.result_origin,terms,&used,false);
        row.callback_loans=(XrLirSliceEffectSpan){from->callback_loans.count?borrowed:0,from->callback_loans.count};
        for (size_t p=0;good && p<from->callback_loans.count;++p) {
            XirModuleCallbackLoan relation=source.callback_loans[from->callback_loans.first+p];
            XrLirSliceEffectKind kind;
            if (relation.callback_parameter>=from->parameter_count || relation.loan_parameter>=from->parameter_count ||
                !lower_slice_effect_kind(relation.loan_kind,&kind) ||
                (kind!=XR_LIR_SLICE_EFFECT_PARAMETER && kind!=XR_LIR_SLICE_EFFECT_CAPTURE) || borrowed>=loans)
                good=lower_unsupported(c,"Slice callback loan lost its actual parameter mapping");
            else relations[borrowed++]=(XrLirSliceCallbackLoan){relation.callback_parameter,kind,relation.loan_parameter};
        }
        if (good && xr_lir_internal_slice_type(c->module,lower_type(c,function->result))) {
            /* Exported parameter identities already include physical captures.
             * Hidden State is appended by Lower and never shifts these ids. */
            for (size_t t = 0; t < row.result_origin.count && good; ++t) {
                XrLirSliceEffect origin = terms[row.result_origin.first + t];
                if (origin.kind != XR_LIR_SLICE_EFFECT_PARAMETER || origin.identity < from->capture_count ||
                    origin.identity >= function->parameter_count ||
                    lower_type(c,function->parameters[origin.identity]) != lower_type(c,function->result) ||
                    (row.result_parameter != UINT32_MAX && row.result_parameter != origin.identity))
                    good = lower_unsupported(c,"Slice result has no unique relocated borrowed input");
                else row.result_parameter = origin.identity;
            }
            if (good && (!row.available || row.result_parameter == UINT32_MAX))
                good = lower_unsupported(c,"Slice result origin is unavailable");
        }
        rows[target] = row;
        /* Both entries lower the same Checked body with the same physical
         * parameter order. Adopting an argument changes its owner only. */
        if (c->consuming && c->consuming[n].id) {
            row.function = c->consuming[n].id;
            rows[row.function] = row;
        }
    }
    if (good && c->math_abs.id && !rows[c->math_abs.id].function)
        rows[c->math_abs.id] = (XrLirSliceFunctionFact){.function=c->math_abs.id,.parameter_count=1,
            .result_parameter=UINT32_MAX,.available=true};
    for (uint32_t i = 0; good && c->nullable_equal && i < c->source->types->count; ++i) {
        const uint32_t target = c->nullable_equal[i].id;
        if (target) {
            rows[target] = (XrLirSliceFunctionFact){.function=target,.parameter_count=2,
                .result_parameter=UINT32_MAX,.available=true};
        }
    }
    if (good) good = borrowed==loans && lower_build(c,xr_lir_internal_slice_effects_set(c->module,
        (XrLirSliceFactsView){.functions=rows,.terms=terms,.callback_loans=relations,
            .function_count=c->module->function_count,.term_count=used,.callback_loan_count=borrowed,
            .callback_loans_complete=source.callback_loans_complete}));
    xr_free(rows); xr_free(terms); xr_free(relations); return good;
}
static bool lower_slice_effects(Lower *c) {
    if (!c->views) return true;
    XirModuleEffectExport *owned = NULL;
    XrXirStatus status = xir_effects_module_export_copy(c->request->closed,&owned);
    bool good = false;
    if (status == XR_XIR_OK) {
        XirModuleEffectExportView view = {0};
        status = xir_effects_module_export_view(owned,&view);
        if (status == XR_XIR_OK) good = lower_slice_effects_receive(c,view);
    }
    xir_effects_module_export_free(owned);
    if (status != XR_XIR_OK) lower_error(c,status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_UNSUPPORTED,
        "Slice calls require completed module WRITE and ORIGIN facts");
    return good;
}
