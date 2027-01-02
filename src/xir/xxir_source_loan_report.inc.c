/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_loan_report.inc.c - Say which loan a use conflicts with, and what to write instead
 *
 * KEY CONCEPT:
 *   The checker knows a loan as a value. The program knows a name that was
 *   given `ref`, a view, or only the variable or the field that an expression
 *   reads. The text names what the program shows.
 */
/* Names a packed class field identity (declaring class and ordinal). */
static bool source_field_name(const XrXirModule *module, uint32_t field, XrXirLiteral *owner,
    XrXirLiteral *name) {
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    uint32_t declaration = field >> XIR_CLASS_FIELD_BITS, ordinal = field & ((1u << XIR_CLASS_FIELD_BITS) - 1u);
    if (!table || declaration >= table->count) return false;
    if (table->declarations) {
        const XrXirNominalDeclaration *d = &table->declarations[declaration];
        if (ordinal >= d->field_count || !d->fields) return false;
        *owner = d->name;
        *name = d->fields[ordinal].name;
        return true;
    }
    const XrXirNominalIdentity *d = table->identities ? &table->identities[declaration] : NULL;
    if (!d || ordinal >= d->field_count || !d->fields) return false;
    *owner = d->name;
    *name = d->fields[ordinal].name;
    return true;
}

/* The conflict of a call with what it borrows, or with the view that LOCATION
 * relates, which stays in use across the call. */
static XrXirStatus source_borrow_conflict(SourceContext *ctx, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location, XirModuleBorrowConflict *conflict) {
    return location->related ?
        xir_effects_view_call(&ctx->compile, effects, module, location->function, location->instruction,
            location->related - 1u, conflict) :
        xir_effects_module_borrow_site(&ctx->compile, effects, module, location->function, location->instruction, conflict);
}

/* What the program shows of a loan: the name of a view, that a name was given
 * `ref`, or that an expression reads the variable or the field itself. */
typedef struct SourceLoanShown {
    const char *name, *advice;
    bool reference, read, variable;
    char subject[160];
} SourceLoanShown;

/* What the program calls the storage that a conflict is about. */
static XrDiagStatus source_conflict_subject(SourceContext *ctx, const XrXirModule *module, const XrXirDiagnostic *location,
    const XirModuleBorrowConflict *conflict, char *text, size_t size) {
    if (conflict->field != UINT32_MAX) {
        XrXirLiteral owner = {0}, field = {0};
        return source_field_name(module, conflict->field, &owner, &field) ?
            source_format(ctx, text, size, "the class field `%.*s.%.*s`", (int)owner.length, (const char *)owner.bytes,
                (int)field.length, (const char *)field.bytes) : source_format(ctx, text, size, "a class field");
    }
    if (conflict->slot < ctx->slot_count) {
        const XrXirSlotFact *slot = &ctx->slot_facts[conflict->slot];
        return source_format(ctx, text, size, "the module variable `%.*s`", (int)slot->name_length, slot->name);
    }
    const char *name = conflict->variable == UINT32_MAX ? NULL :
        source_variable_name(ctx, location->function, location->instruction, conflict->variable);
    return name ? source_format(ctx, text, size, "the variable `%s`", name) :
        source_format(ctx, text, size, conflict->variable == UINT32_MAX ? "this data" : "a variable that a closure uses too");
}

/* Describes the loan VALUE. CONFLICT says which storage is lent, or NULL to follow the value there. */
static bool source_loan_shown(SourceContext *ctx, const XrXirModule *module, const XrXirDiagnostic *location, uint32_t value,
    const XirModuleBorrowConflict *conflict, SourceLoanShown *shown) {
    const XrXirFunction *body = &module->functions[location->function];
    const uint32_t made = value < body->parameter_count ? UINT32_MAX : value - body->parameter_count;
    XirModuleBorrowConflict lent = {.slot = UINT32_MAX, .field = UINT32_MAX, .variable = UINT32_MAX};
    if (conflict) lent = *conflict;
    else if (!xir_class_field_root(module->types, body, value, &lent.field) &&
        !xir_module_slot_root(module, body, value, &lent.slot)) lent.variable = xir_storage_root(module->types, body, value);
    const bool place = made < body->instruction_count && body->instructions[made].op == XR_XIR_PLACE_LOAN;
    /* Only a name reaches the place through its loan. */
    shown->reference = false;
    for (uint32_t i = 0; place && i < body->instruction_count; ++i)
        if (body->instructions[i].op == XR_XIR_LOAN_PLACE && body->instructions[i].args[1] == value) shown->reference = true;
    shown->read = place && !shown->reference;
    if (shown->read) {
        const XrXirType type = xr_xir_place_type(module->types, body, body->instructions[made].args[0]);
        /* Interpret a type parameter in the function that made the loan. */
        const uint32_t current = ctx->function;
        ctx->function = location->function;
        shown->advice = source_read_advice(ctx, type, lent.variable < body->parameter_count, "keep the value in a `const` first");
        ctx->function = current;
    }
    shown->name = place ? NULL : source_variable_name(ctx, location->function, location->instruction, value);
    shown->variable = lent.variable != UINT32_MAX;
    return source_conflict_subject(ctx, module, location, &lent, shown->subject, sizeof(shown->subject)) == XR_DIAG_OK;
}

/* What the program calls the loan that a call conflicts with. */
static const char *source_conflict_loan(const XirModuleBorrowConflict *conflict) {
    return conflict->named || !conflict->view ? "ref to" : conflict->view == 1 ? "Slice of" : "MutSlice of";
}

/* A loan of what a generator uses when its Iterator ends. Where an operation
 * ends it, no call has a name. */
static XrDiagStatus source_ends_explain(SourceContext *ctx, const XirModuleBorrowConflict *conflict, const SourceLoanShown *shown,
    const char *callee, const char *generator, char *text, size_t size) {
    const char *loan = shown->read ? "read" : source_conflict_loan(conflict), *of = shown->read ? " of" : "";
    const char *by = conflict->unknown ? "may use it too" : conflict->view == 1 ? "changes it" : "uses it";
    return source_format(ctx, text, size, "E0382: the %s%s %s conflicts with %s%s, which may end an Iterator of %s whose cleanup %s",
        loan, of, shown->subject, callee ? "the call of " : "this", callee ? callee : "", generator, by);
}

/* A call that changes what an expression around it still reads. */
static XrDiagStatus source_read_explain(SourceContext *ctx, const XirModuleBorrowConflict *conflict, const char *call,
    const char *callee, const char *inside, const SourceLoanShown *shown, char *text, size_t size) {
    return source_format(ctx, text, size,
        "E0382: %s%s %s %s%s%s while its value is still being read here; %s", call, callee,
        conflict->unknown ? "runs code that may change" : conflict->field != UINT32_MAX ? "may change" : "changes",
        shown->subject, inside ? " in " : "", inside ? inside : "", shown->advice);
}

/* A call that conflicts with what it borrows, or with a view that stays in use across it. */
static void source_borrow_explain(SourceContext *ctx, const XrXirModule *module,
    const XrXirEffects *effects, const XrXirDiagnostic *location) {
    XirModuleBorrowConflict conflict = {0};
    XrXirStatus status = source_borrow_conflict(ctx, module, effects, location, &conflict);
    if (status == XR_XIR_OK && conflict.unknown_owner) {
        source_fail_location(ctx, location, XR_XIR_BAD_TYPE,
            conflict.view == 1 ? "E0382: the call may change the module variable that this Slice borrows from" :
                "E0382: the call may use the module variable that this MutSlice borrows from");
        return;
    }
    if (status != XR_XIR_OK || !xir_module_borrow_conflicts(&conflict) ||
        (conflict.slot != UINT32_MAX && conflict.slot >= ctx->slot_count)) {
        source_fail(ctx, NULL, status != XR_XIR_OK ? status : XR_XIR_BAD_STRUCTURE, "invalid borrow conflict cause");
        return;
    }
    char message[512];
    SourceLoanShown shown;
    const XrXirOp op = module->functions[location->function].instructions[location->instruction].op;
    const bool step = xr_xir_op_advances_iterator(op) || op == XR_XIR_ITERATOR_CLOSE;
    const SourceFunctionLabel callee = source_function_label(ctx, conflict.callee);
    const SourceFunctionLabel access = source_function_label(ctx, conflict.access_function);
    const char *call = step ? "a step of the Iterator" : "the call of ", *called = step ? "" :
        xr_xir_op_is_requirement(op) ? "an interface method" : callee.text;
    const bool field = conflict.field != UINT32_MAX, change = conflict.view == 1;
    /* A field is reached through a value, so no one place stands for its use. */
    const bool inside = conflict.access_function < module->function_count && conflict.access_function != conflict.callee &&
        conflict.access_function != location->function && !conflict.unknown && !field;
    const char *action = conflict.unknown ? change ? field ? "runs code that may change that field too" : "may change it too" :
            field ? "runs code that may use that field too" : "may use it too" :
        field ? change ? "may change that field of the same object" : "may use that field of the same object" :
            change ? "changes it" : "uses it";
    const bool named = xr_xir_op_references_function(op) || xr_xir_op_is_call_invoke(op) || op == XR_XIR_CALL_INDIRECT ||
        xr_xir_op_is_requirement(op);
    const bool made = source_loan_shown(ctx, module, location, conflict.loan, &conflict, &shown) &&
        (conflict.ends ? source_ends_explain(ctx, &conflict, &shown, named ? called : NULL, access.text, message, sizeof(message)) :
        shown.read ? source_read_explain(ctx, &conflict, call, called, inside ? access.text : NULL, &shown,
            message, sizeof(message)) :
        source_format(ctx, message, sizeof(message), "E0382: the %s %s conflicts with %s%s, which %s%s%s",
            source_conflict_loan(&conflict), shown.subject, call, called, action, inside ? " in " : "",
            inside ? access.text : "")) == XR_DIAG_OK;
    source_fail_location(ctx, location, made ? XR_XIR_BAD_TYPE : XR_XIR_BUDGET,
        made ? message : "borrow conflict diagnostic exhausted");
    if (made && !conflict.view && !field) source_mistake_ref_call(ctx, conflict.callee);
}

/* A function lends a field while it runs a callback. Either the function that LOCATION passes may
 * change the field, or nobody who uses the first function that way can check what it passes. */
static void source_callback_path_explain(SourceContext *ctx, const XrXirModule *module, const XrXirEffects *effects,
    const XrXirDiagnostic *location) {
    XirCallbackPathFailure failure = {0};
    XrXirStatus status = xir_effects_callback_path_failure(effects, &failure);
    if (status != XR_XIR_OK || failure.use == XIR_CALLBACK_PATH_KEPT || failure.path.function >= module->function_count) {
        source_fail(ctx, NULL, status != XR_XIR_OK ? status : XR_XIR_BAD_STRUCTURE, "invalid callback cause");
        return;
    }
    const SourceFunctionLabel runs = source_function_label(ctx, failure.path.function);
    const char *written = source_physical_name(ctx, failure.path.function, failure.path.parameter);
    const char *parameter = written ? written : "a callback";
    XrXirLiteral owner = {0}, name = {0};
    char field[160], message[512];
    const bool named = source_field_name(module, failure.path.field, &owner, &name);
    XrDiagStatus made = named ? source_format(ctx, field, sizeof(field), "the class field `%.*s.%.*s`", (int)owner.length,
        (const char *)owner.bytes, (int)name.length, (const char *)name.bytes) : source_format(ctx, field, sizeof(field), "a class field");
    static const char *const places[] = {
        [XIR_CALLBACK_PATH_VALUE] = "so it cannot be a function value",
        [XIR_CALLBACK_PATH_OVERRIDE] = "so it cannot override a method that does not do the same",
        [XIR_CALLBACK_PATH_IMPLEMENTATION] = "so it cannot stand for a method of an interface"};
    if (made == XR_DIAG_OK && failure.use == XIR_CALLBACK_PATH_CALL)
        made = source_format(ctx, message, sizeof(message), "E0382: %s runs `%s` while %s is borrowed, and the function that it "
            "gets here may use that field", runs.text, parameter, field);
    else if (made == XR_DIAG_OK)
        made = source_format(ctx, message, sizeof(message), "E0382: %s runs `%s` while %s is borrowed. Only a call that names it "
            "can check what it passes, %s", runs.text, parameter, field, places[failure.use]);
    source_fail_location(ctx, location, made == XR_DIAG_OK ? XR_XIR_BAD_TYPE : XR_XIR_BUDGET,
        made == XR_DIAG_OK ? message : "callback diagnostic exhausted");
    if (location->instruction >= ctx->functions[location->function].instruction_count ||
        !ctx->bodies[location->function].debug_points) return;
    const XrXirSourceRange range = source_instruction_position(ctx, location->function, location->instruction);
    if (range.line <= 0) return;
    ctx->diagnostic.line = range.line;
    ctx->diagnostic.column = range.column;
}

/* A use, or a wait, that a loan of the same function does not allow. */
static const char *source_loan_cause(SourceContext *ctx, const XrXirDiagnostic *location, char *text, size_t size) {
    XrXirDeclarations declarations;
    const XrXirModule module = source_module_view(ctx, &declarations);
    SourceLoanShown shown;
    if (!location->related || location->function >= ctx->function_count ||
        !source_loan_shown(ctx, &module, location, location->related - 1u, NULL, &shown)) return NULL;
    /* What a function has of its own is shared only when a closure uses it. */
    const char *meanwhile = shown.variable ? "and a closure that uses it too could change it meanwhile" :
        "and another task could change it meanwhile";
    XrDiagStatus status = location->reason == XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND ?
        shown.read ? source_format(ctx, text, size, "E0382: this may wait while %s is still being read, %s; %s",
            shown.subject, meanwhile, shown.advice) :
        source_format(ctx, text, size, "E0382: this may wait while %s is still borrowed, %s; end the borrow first",
            shown.subject, meanwhile) :
        shown.read ? source_format(ctx, text, size, "E0382: this may change %s while its value is still being read here; %s",
            shown.subject, shown.advice) :
        shown.reference ? source_format(ctx, text, size, "E0382: this use conflicts with a ref to %s that is still in use",
            shown.subject) :
        shown.name ? source_format(ctx, text, size, "E0382: this use conflicts with `%s`, which still borrows the same data",
            shown.name) : XR_DIAG_BAD_ARGUMENT;
    return status == XR_DIAG_OK ? text : NULL;
}

/* Why a view of one parameter cannot be the result that borrows from another. */
static const char *source_other_source_cause(SourceContext *ctx, const XrXirDiagnostic *location, char *text, size_t size) {
    if (!location->related || location->function >= ctx->function_count) return NULL;
    const char *name = source_variable_name(ctx, location->function, location->instruction, location->related - 1u);
    return name && source_format(ctx, text, size, "E0383: the result borrows from `%s`, so a view of anything else "
        "cannot be returned", name) == XR_DIAG_OK ? text : NULL;
}
