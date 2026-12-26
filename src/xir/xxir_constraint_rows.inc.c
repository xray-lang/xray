/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_constraint_rows.inc.c - Bounds that a function chosen by type defines
 *
 * KEY CONCEPT:
 *   An interface without methods that bounds a function chosen by type stands
 *   for the types this function is implemented for. Its rows are the only list
 *   of them, so a class that names the interface does not join them.
 */

/* Whether requirement `r` is such an interface, and the function that has the rows. */
static bool requirement_by_rows(const ConstraintObligation *task, uint32_t r, uint32_t *function) {
    const XrXirInterfaceApplication *required = &task->requirement.interfaces[r];
    const XirMetadataDomain *domain = task->declaration_domain;
    const XrXirTypes *types = task->requirement_types ? task->requirement_types : domain->types;
    const XrXirInterfaceTable *table = types ? types->interfaces : NULL;
    if (required->argument_count || !table || required->declaration >= table->count ||
        table->declarations[required->declaration].method_count ||
        table->declarations[required->declaration].parent_count || !domain->declarations || !domain->generics)
        return false;
    for (uint32_t n = 0; n < domain->declarations->type_selection_count; ++n) {
        const XrXirTypeSelection *row = &domain->declarations->type_selections[n];
        if (row->function != row->implementation || row->function >= domain->function_count) continue;
        const XrXirGeneric *generic = &domain->generics[row->function];
        if (generic->parameter_count != 1 || generic->constraints[0].interface_count != 1 ||
            generic->constraints[0].interfaces[0].declaration != required->declaration) continue;
        *function = row->function;
        return true;
    }
    return false;
}

/* The first row that fits decides. What stands for the parameters of its
 * implementation has to meet their bounds in turn. */
static XrXirStatus proof_by_rows(ConstraintProof *proof, const ConstraintObligation *task, uint32_t function) {
    const XirMetadataDomain *domain = task->declaration_domain;
    const XrXirTypes *from = domain->types, *to = proof->environment.types;
    XirTypeView subject = {.types = to, .type = task->subject};
    XirTypeSelected chosen;
    XrXirStatus status = xir_type_selection_find(domain->declarations, from, function, &subject, 1,
        proof->environment.control, &chosen);
    if (status != XR_XIR_OK) return status;
    if (!chosen.row) return XR_XIR_BAD_TYPE;
    const XrXirGeneric *formal = &domain->generics[chosen.row->implementation];
    if (formal->parameter_count != chosen.count) return XR_XIR_BAD_STRUCTURE;
    XrXirType arguments[XIR_TYPE_SELECTION_BINDERS];
    for (uint32_t p = 0; p < chosen.count; ++p) {
        XirTypeView part = chosen.arguments[p];
        if (part.types != to || part.argument_count || part.type == task->subject) return XR_XIR_BAD_STRUCTURE;
        arguments[p] = part.type;
        ConstraintObligation goal = {.declaration_domain = domain, .requirement = formal->constraints[p],
            .subject = part.type};
        status = proof_enqueue(proof, goal);
        if (status != XR_XIR_OK) return status;
    }
    /* The choice compares places in the tables of nominal types. Two programs
     * have two tables, so there the types it named have to be the same ones. */
    if (!from || !to || from->nominals == to->nominals) return XR_XIR_OK;
    XirTypeMatchRead match = {from, to, arguments, chosen.count, chosen.row->form, task->subject, proof->read};
    return xir_type_match_read_identities(proof->budget, &match, proof->environment.control, &proof->nominal_work);
}
