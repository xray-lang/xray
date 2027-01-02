#include "../types/xty_native_opaque.h"
/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_implements.inc.c - Explicit declaration-owned method witnesses
 */
static bool source_implementation_applications(SourceContext *ctx) {
    uint32_t count = 0;
    for (SourceLibraryUnit *unit=ctx->library_units; unit; unit=unit->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (unit->implementations.count>UINT32_MAX-count)
            return source_fail(ctx,NULL,XR_XIR_BUDGET,"imported implementation count exhausted");
        count+=unit->implementations.count;
    }
    for (uint32_t d = 0; d < ctx->nominals.count; ++d) {
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library || xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id)) continue;
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceNominalDeclaration declaration;
        if (!source_nominal_declaration(ctx,owner->node,&declaration)) return false;
        if (declaration.interface_count < 0 || (declaration.interface_count && !declaration.interfaces))
            return source_fail(ctx,owner->node,XR_XIR_BAD_STRUCTURE,"implemented interface applications are malformed");
        for (int i=0;i<declaration.interface_count;++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            bool marker=ctx->nominals.declarations[d].kind==XR_XIR_NOMINAL_CLASS &&
                source_sendable_marker(ctx,declaration.interfaces[i]);
            if(ctx->diagnostic.status==XR_XIR_OK && !marker)marker=source_mem_length_marker(ctx,d,declaration.interfaces[i]);
            if(ctx->diagnostic.status==XR_XIR_OK && !marker)marker=source_hashable_owner_marker(ctx,owner,declaration.interfaces[i]);
            if(ctx->diagnostic.status!=XR_XIR_OK)return false;
            if(marker)continue;
            if (count==UINT32_MAX) return source_fail(ctx,owner->node,XR_XIR_BUDGET,"implementation count exhausted");
            ++count;
        }
    }
    XrXirImplementation *records = count ? source_alloc(ctx,count,sizeof(*records)) : NULL;
    if (count && !records) return false;
    ctx->implementations.records = records; ctx->implementations.count = count;
    uint32_t next = 0;
    for (SourceLibraryUnit *unit=ctx->library_units; unit; unit=unit->next) {
        for (uint32_t i=0; i<unit->implementations.count; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            records[next++]=unit->implementations.records[i];
        }
    }
    SourceTypeScope saved = ctx->type_scope;
    uint32_t module = ctx->module;
    bool ok = true;
    for (uint32_t d = 0; d < ctx->nominals.count && ok; ++d) {
        SourceName *owner = ctx->nominal_sources[d];
        if (owner->checked_library || xir_native_opaque_storage(ctx->nominals.declarations[d].native.native_id)) continue;
        SourceNominalDeclaration declaration;
        if (!source_nominal_declaration(ctx,owner->node,&declaration)) { ok = false; break; }
        ctx->module = owner->module;
        ctx->type_scope = (SourceTypeScope){true,owner->node,declaration.parameters,
            (uint32_t)declaration.parameter_count,0};
        uint32_t first = next;
        for (int i = 0; i < declaration.interface_count && ok; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) {ok=false;break;}
            bool marker=ctx->nominals.declarations[d].kind==XR_XIR_NOMINAL_CLASS &&
                source_sendable_marker(ctx,declaration.interfaces[i]);
            if(ctx->diagnostic.status==XR_XIR_OK && !marker)marker=source_mem_length_marker(ctx,d,declaration.interfaces[i]);
            if(ctx->diagnostic.status==XR_XIR_OK && !marker)marker=source_hashable_marker(ctx,declaration.interfaces[i]);
            if(ctx->diagnostic.status!=XR_XIR_OK){ok=false;break;}
            if(marker)continue;
            if(next>=count || !records){ok=source_fail(ctx,owner->node,XR_XIR_BAD_STRUCTURE,"implementation inventory changed between passes");break;}
            XrXirImplementation *record = &records[next++]; record->nominal_declaration = d;
            ok = source_interface_application(ctx,owner->node,declaration.interfaces[i],&record->application);
            for (uint32_t earlier = first; earlier + 1 < next && ok; ++earlier) {
                bool same = false;
                ok = source_constraint_same(ctx,&records[earlier].application,&record->application,&same);
                if (ok && same) ok = source_fail(ctx,owner->node,XR_XIR_BAD_TYPE,"the class names the same interface twice");
            }
        }
    }
    ctx->type_scope = saved; ctx->module = module;
    if(ok && ctx->diagnostic.status==XR_XIR_OK && next!=count)
        ok=source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"implementation inventory was not filled");
    return ok && ctx->diagnostic.status==XR_XIR_OK;
}
/* A caller that reaches a method through what it stands for sees only that
 * declaration, so the method cannot ask for more. */
static bool source_thread_mismatch(SourceContext *ctx, uint32_t function, const char *declared) {
    char message[sizeof(ctx->diagnostic.message)];
    snprintf(message, sizeof(message), "E0374: this method is a '%s fn', and %s can be called from other threads",
        ctx->identities[function].promises & XR_XIR_FUNCTION_MAIN ? "main" : "pinned", declared);
    return source_fail(ctx, ctx->bodies[function].node, XR_XIR_BAD_TYPE, message);
}
static bool source_implementation_fits(SourceContext *ctx, uint32_t function, XrXirType signature) {
    const XrXirTypeNode requirement = *xr_xir_callable_signature(&ctx->types,signature);
    const char *reason = NULL;
    XrXirStatus escape_status = xr_xir_escape_callable_match(&ctx->functions[function], 1, &requirement, &reason);
    if (escape_status != XR_XIR_OK)
        return source_fail(ctx, ctx->bodies[function].node, escape_status, reason);
    if (xr_xir_callable_thread_level(xir_thread_flags(ctx->identities[function].promises)) >
            xr_xir_callable_thread_level(requirement.flags))
        return source_thread_mismatch(ctx, function, "the interface method it implements");
    return true;
}
static bool source_implementation_signature(SourceContext *ctx, SourceNode *node,
    const XrXirImplementationBinding *binding, uint32_t nominal_count, XrXirType *signature) {
    const XrXirInterfaceMethod *method =
        &ctx->interfaces.declarations[binding->requirement.declaration].methods[binding->member];
    uint32_t parent = binding->requirement.argument_count, own = method->own_parameter_count;
    if (parent > 65536 || own > 65536 - parent || nominal_count > 65536 - own)
        return source_fail(ctx,node,XR_XIR_BUDGET,"implementation method parameter count exhausted");
    uint32_t count = parent + own;
    XrXirType *types = count ? source_alloc(ctx,count,sizeof(*types)) : NULL;
    if (count && !types) return false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        types[p] = p < parent ? binding->requirement.arguments[p] :
            (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + nominal_count + p-parent);
    }
    SourceSubstitution substitution = {types,count};
    return source_substitute(ctx,&substitution,method->signature,0,signature);
}
static bool source_implementation_bindings(SourceContext *ctx, XrXirImplementation *implementation) {
    SourceName *owner = ctx->nominal_sources[implementation->nominal_declaration];
    /* Imported witness identities were fully mapped with their function unit.
     * Do not regenerate them by lexical name here.
     * The common verifier below proves all mapped requirements and signatures. */
    if (owner->checked_library) return true;
    ctx->module = owner->module;
    XrXirTypes input = ctx->types;
    uint32_t nominal_count = ctx->nominals.declarations[owner->index].parameter_count;
    XrXirInterfaceClosure *closure = NULL;
    XrXirInterfaceClosureRoots roots = {&ctx->interfaces,&input,&implementation->application,1,nominal_count};
    XrXirStatus status = xr_xir_compile_interface_closure_build(&ctx->compile, &roots, &closure);
    if (status != XR_XIR_OK) return source_fail(ctx,owner->node,status,"implementation requirements are invalid");
    bool ok = false;
    uint32_t count = xr_xir_interface_closure_requirement_count(closure);
    XrXirImplementationBinding *bindings = count ? source_alloc(ctx,count,sizeof(*bindings)) : NULL;
    if (count && !bindings) goto done;
    const XrXirTypes *pool = xr_xir_interface_closure_types(closure);
    for (uint32_t r = 0; r < count; ++r) {
        const XrXirInterfaceRequirement *requirement = xr_xir_interface_closure_requirement(closure,r);
        char *name = source_alloc(ctx,(uint64_t)requirement->name.length + 1,1);
        if (!name || !((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        if (!source_copy_bytes(ctx, owner->node, name, requirement->name.bytes, requirement->name.length)) goto done;
        SourceName *method = find_name(ctx,ctx->nominal_methods[owner->index],name);
        if (!method) { source_fail(ctx,owner->node,XR_XIR_BAD_TYPE,"E0367: explicit implementation is missing a method"); goto done; }
        if (ctx->identities[method->index].promises & XR_XIR_FUNCTION_UNSAFE) {
            source_unsafe_fail(ctx,method->node,method->index,"unsafe method '%.*s' cannot implement an interface requirement"); goto done;
        }
        if (ctx->identities[method->index].method_kind != XR_XIR_READ_METHOD ||
            ctx->generics[method->index].parameter_count != nominal_count + requirement->own_parameter_count) {
            source_fail(ctx,method->node,XR_XIR_BAD_TYPE,"interface implementation requires a read instance method with matching own parameters"); goto done;
        }
        XrXirType signature;
        if (!source_reify_application(ctx,owner->node,pool,
            xr_xir_interface_closure_application(closure,requirement->application),&bindings[r].requirement)) goto done;
        bindings[r].member = requirement->member; bindings[r].function = method->index;
        if (!source_implementation_signature(ctx,owner->node,&bindings[r],nominal_count,&signature) ||
            !source_implementation_fits(ctx,method->index,signature)) goto done;
    }
    implementation->bindings = bindings; implementation->binding_count = count; ok = true;
done:
    xr_xir_compile_interface_closure_free(closure);
    return ok;
}
/* fn(P...) -> R as the language spells a callable type; a unit result is left out. */
static void source_signature_text(SourceContext *ctx, XrValueFormatSink sink,
    const XrXirCallableParameter *parameters, uint32_t count, XrXirType result, bool rest) {
    source_obligation_text(sink, "fn(");
    for (uint32_t p = 0; p < count; ++p) {
        if (p) source_obligation_text(sink, ", ");
        if (parameters[p].mode == XR_PARAM_MOVE) source_obligation_text(sink, "move ");
        XrXirType type = parameters[p].type;
        if (rest && p + 1 == count) {
            source_obligation_text(sink, "...");
            type = xr_xir_array_element(&ctx->types, type);
        }
        if (!source_type_text(ctx, sink, type, true)) source_obligation_text(sink, "?");
    }
    source_obligation_text(sink, ")");
    if (result == XR_XIR_UNIT) return;
    source_obligation_text(sink, " -> ");
    if (!source_type_text(ctx, sink, result, true)) source_obligation_text(sink, "?");
}
/* Says which method of which class disagrees with the interface it
 * implements: its signature against the required one, or the errors it may
 * throw that the requirement does not allow. */
static bool source_witness_message(SourceContext *ctx, const XrXirImplementationSite *site,
    char *message, size_t capacity) {
    const XrXirImplementation *record = &((const XrXirImplementation *) ctx->implementations.records)[site->record];
    const XrXirImplementationBinding *binding = NULL;
    for (uint32_t b = 0; b < record->binding_count && !binding; ++b)
        if (record->bindings[b].function == site->function) binding = &record->bindings[b];
    XrXirType required;
    const XrXirNominalDeclaration *owner = &ctx->nominals.declarations[site->nominal];
    if (!binding || !source_implementation_signature(ctx, NULL, binding, owner->parameter_count, &required)) return false;
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, required);
    const XrXirInterfaceDeclaration *interface = &ctx->interfaces.declarations[binding->requirement.declaration];
    XrXirLiteral method = interface->methods[binding->member].name;
    const XrXirFunction *f = &ctx->functions[site->function];
    if (!signature || !f->parameter_count) return false;
    SourceObligationText text = {message, 0, capacity - 1};
    XrValueFormatSink sink = {&text, source_obligation_write};
    char head[256];
    bool error = site->part == XR_XIR_SITE_ERROR;
    snprintf(head, sizeof(head), "%s: %s '%.*s' method '%.*s' ", error ? "E0332" : "E0367",
        owner->kind == XR_XIR_NOMINAL_CLASS ? "Class" : owner->kind == XR_XIR_NOMINAL_STRUCT ? "Struct" : "Enum", (int) owner->name.length, (const char *) owner->name.bytes,
        (int) method.length, (const char *) method.bytes);
    source_obligation_text(sink, head);
    if (error) {
        source_obligation_text(sink, "may throw '");
        if (!source_type_text(ctx, sink, f->error_type, true)) source_obligation_text(sink, "?");
        snprintf(head, sizeof(head), "', which interface '%.*s' does not allow",
            (int) interface->name.length, (const char *) interface->name.bytes);
        source_obligation_text(sink, head);
    } else {
        snprintf(head, sizeof(head), "does not match signature required by interface '%.*s': expected '",
            (int) interface->name.length, (const char *) interface->name.bytes);
        source_obligation_text(sink, head);
        source_signature_text(ctx, sink, signature->parameters, signature->parameter_count, signature->result, false);
        source_obligation_text(sink, "', found '");
        uint32_t found = f->parameter_count - 1;
        XrXirCallableParameter *actual = found ? source_alloc(ctx, found, sizeof(*actual)) : NULL;
        if (found && !actual) return false;
        for (uint32_t p = 0; p < found; ++p)
            actual[p] = (XrXirCallableParameter){f->parameters[p + 1], xr_xir_declared_parameter_mode(&ctx->types,
                f->parameters[p + 1], f->consume_parameters, f->consume_parameter_count, p + 1), 0};
        source_signature_text(ctx, sink, actual, found, f->result,
            ctx->identities[site->function].promises & XR_XIR_FUNCTION_REST);
        source_obligation_text(sink, "'");
        const XrXirInterfaceMethod *asked = &interface->methods[binding->member];
        const XrXirGeneric *generic = &ctx->generics[site->function];
        for (uint32_t p = 0; p < asked->own_parameter_count && owner->parameter_count + p < generic->parameter_count; ++p) {
            if (asked->constraints[p].markers == generic->constraints[owner->parameter_count + p].markers) continue;
            source_obligation_text(sink, ", where the constraints of ");
            source_obligation_type(ctx, sink, (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + owner->parameter_count + p));
            source_obligation_text(sink, " differ");
            break;
        }
    }
    message[text.used] = 0;
    return true;
}
/* Reports a failed witness check at the method that does not fit, at its
 * throws clause when the errors disagree, or at the class when no single
 * method was at fault. */
static bool source_witness_failure(SourceContext *ctx, const XrXirImplementationSite *site, XrXirStatus status,
    const char *fallback) {
    if (site->nominal >= ctx->nominals.count || !ctx->nominal_sources || !ctx->nominal_sources[site->nominal])
        return source_fail(ctx, NULL, status, fallback);
    SourceName *owner = ctx->nominal_sources[site->nominal];
    ctx->module = owner->module;
    if (status != XR_XIR_BAD_TYPE || site->record >= ctx->implementations.count || site->function >= ctx->function_count)
        return source_fail(ctx, owner->node, status, fallback);
    char message[sizeof(ctx->diagnostic.message)];
    uint32_t saved = ctx->function;
    ctx->function = site->function;
    bool explained = source_witness_message(ctx, site, message, sizeof(message));
    ctx->function = saved;
    ctx->module = owner->module;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    SourceNode *method = ctx->bodies[site->function].node;
    SourceThrowsClause throws = {0};
    if (method && source_is_method(ctx, method)) throws = source_method_decl_form(ctx, method).throws_clause;
    else if (method && source_item(ctx, method) == XR_HIR_DEF_FUNCTION) throws = source_function_decl_form(ctx, method).throws_clause;
    bool at_throws = explained && site->part == XR_XIR_SITE_ERROR && throws.line > 0;
    return source_fail_position(ctx, method ? method : owner->node, at_throws ? throws.line : 0,
        at_throws ? throws.column : 0, status, explained ? message : fallback);
}
/* Reports a class that does not fit the class it extends, at the method or the
 * field that is the reason, or at the class when it is neither. */
static bool source_class_declaration_failure(SourceContext *ctx, const XirClassDeclarationSite *site, XrXirStatus status) {
    const char *message = "E0374: the class does not fit the class it extends";
    if (site->function < ctx->function_count) return source_fail(ctx, ctx->bodies[site->function].node, status, message);
    if (site->nominal >= ctx->nominals.count) return source_fail(ctx, NULL, status, message);
    SourceName *owner = ctx->nominal_sources[site->nominal];
    const XrXirNominalDeclaration *declared = &ctx->nominals.declarations[site->nominal];
    SourceNode *field = site->field < declared->field_count ?
        source_obligation_field(ctx, owner, declared->fields[site->field].name) : NULL;
    return field ? source_fail(ctx, field, status, "E0374: a derived field cannot hide an inherited member") :
        source_fail(ctx, owner->node, status, message);
}
static bool source_implementations_bind(SourceContext *ctx) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx,&declarations);
    XrXirStatus status = xr_xir_compile_types_structure_verify(&ctx->compile, module.types);
    if (status == XR_XIR_OK) status = xr_xir_compile_generics_structure_verify(&ctx->compile, &module);
    if (status != XR_XIR_OK)
        return source_structure_failure(ctx,&module,status,"one of these declarations uses a type in a place that does not allow it");
    if (!source_hashable_prepare(ctx)) return false;
    if (!source_implementation_applications(ctx)) return false;
    XrXirImplementation *records = (XrXirImplementation *)ctx->implementations.records;
    for (uint32_t i = 0; i < ctx->implementations.count; ++i)
        if (!source_implementation_bindings(ctx,&records[i])) return false;
    /* Whether a declaration may hold `Box<i64>` can depend on its fields. */
    if (!source_applied_fields_all(ctx)) return false;
    module = source_module_view(ctx,&declarations);
    status = xr_xir_compile_types_structure_verify(&ctx->compile, module.types);
    if (status == XR_XIR_OK) status = xr_xir_compile_generics_structure_verify(&ctx->compile, &module);
    if (status != XR_XIR_OK) return source_structure_failure(ctx,&module,status,"bound implementation type structure is invalid");
    XrXirImplementationSite witness;
    status = xr_xir_compile_implementations_verify(&ctx->compile, &module, &witness);
    if (status != XR_XIR_OK)
        return source_witness_failure(ctx,&witness,status,"implementation witness definition obligations failed");
    /* Only the declared prefix exists here. Closure and entry producers fill
     * their reserved rows before the common checker admits the full module. */
    module.function_count = ctx->first_closure;
    XrXirConstraintSite site = {0};
    status = xr_xir_compile_declaration_value_constraints_verify(&ctx->compile, &module, &site);
    if (status != XR_XIR_OK) return source_declaration_failure(ctx,&module,&site,status,"declaration type obligations failed");
    ctx->implementations_ready = true; return true;
}

/* A generator participates in dispatch through its factory. Check overrides
 * once those factories own the visible names and default arguments. */
static bool source_class_overrides(SourceContext *ctx, uint32_t **witnesses) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirStatus status;
    for (uint32_t f = 0; f < module.function_count; ++f) {
        if (!(f % 64) && !source_request_poll(ctx, NULL)) return false;
        const XrXirFunctionIdentity *identity = &ctx->identities[f];
        if (!(identity->promises & XR_XIR_FUNCTION_OVERRIDE) || !identity->nominal_owner) continue;
        SourceName *base = source_overridden_method(ctx, f);
        if (!base) continue;
        if (ctx->implementations.count) {
            if (!*witnesses) *witnesses = source_alloc(ctx, module.function_count, sizeof(**witnesses));
            if (!*witnesses) return false;
            (*witnesses)[base->index] = UINT32_MAX;
        }
        /* Defaults end the parameters, so the last one tells about all. */
        const uint32_t fixed = ctx->functions[f].parameter_count - (identity->promises & XR_XIR_FUNCTION_REST ? 1u : 0u);
        const XrXirDefaultBinding *redefined = NULL;
        if (fixed && !source_default_binding_get(ctx, ctx->bodies[f].node, f, fixed - 1, &redefined)) return false;
        if (redefined) return source_fail(ctx, ctx->bodies[f].node, XR_XIR_BAD_TYPE,
            "E0374: an override cannot redefine default arguments; a call takes them from the method that it overrides");
        const char *reason = NULL;
        status = xr_xir_escape_function_match(&ctx->functions[f], &ctx->functions[base->index], &reason);
        if (status != XR_XIR_OK) return source_fail(ctx, ctx->bodies[f].node, status, reason);
        if ((identity->promises ^ ctx->identities[base->index].promises) & XR_XIR_FUNCTION_UNSAFE)
            return source_unsafe_fail(ctx, ctx->bodies[f].node, f,
                "override '%.*s' must be unsafe exactly when the method it overrides is");
        if (xr_xir_callable_thread_level(xir_thread_flags(identity->promises)) >
                xr_xir_callable_thread_level(xir_thread_flags(ctx->identities[base->index].promises)))
            return source_thread_mismatch(ctx, f, "the method it overrides");
    }
    XirClassDeclarationSite misfit = XIR_CLASS_DECLARATION_SITE_NONE;
    XirClassMethodIndex methods = {0};
    status = xir_compile_class_method_index_prepare(&ctx->compile, &module, &methods, ctx->request);
    if (status == XR_XIR_OK) status = xir_compile_class_declarations_verify(&module, &methods, &misfit, ctx->request);
    xir_compile_class_method_index_free(&methods);
    return status == XR_XIR_OK || source_class_declaration_failure(ctx, &misfit, status);
}

/* One witness per overridden slot. The call has the same shape as a written
 * method call, so both specialization and effect inference can keep using
 * the implementation table, including when the caller takes a method value. */
static bool source_dispatch_witness(SourceContext *ctx, uint32_t slot, uint32_t *output) {
    uint32_t index = ctx->function_count;
    if (index >= ctx->compile.limits.functions || index >= ctx->function_capacity)
        return source_fail(ctx, ctx->bodies[slot].node, XR_XIR_BUDGET, "method witness capacity exhausted");
    const SourceFunction *original = &ctx->bodies[slot];
    const XrXirFunction *target = &ctx->functions[slot];
    SourceFunction *body = &ctx->bodies[index];
    char *name = source_alloc(ctx, 40, 1);
    if (!name || source_format(ctx, name, 40, "$dispatch%u", slot) != XR_DIAG_OK)
        return source_fail(ctx, original->node, XR_XIR_BUDGET, "method witness name exhausted");
    body->node = original->node;
    body->module = original->module;
    body->declaration = original->declaration;
    body->type_owner = original->type_owner;
    body->parameters = original->parameters;
    ctx->identities[index] = ctx->identities[slot];
    ctx->identities[index].promises &= ~XR_XIR_FUNCTION_OVERRIDE;
    ctx->functions[index] = (XrXirFunction){
        .name=name, .name_length=(uint32_t)source_text_size(ctx, name),
        .parameters=target->parameters, .parameter_count=target->parameter_count,
        .result=target->result, .error_type=target->error_type,
        .consume_parameters=target->consume_parameters, .consume_parameter_count=target->consume_parameter_count,
        .escaping_parameters=target->escaping_parameters, .escaping_parameter_count=target->escaping_parameter_count
    };
    ++ctx->function_count;
    ctx->function = index;
    ctx->module = body->module;
    ctx->returned = false;
    SourceName method = {.index=slot, .declaration=original->declaration};
    SourceValue receiver = {.id=0, .type=target->parameters[0]}, bound;
    if (!source_class_method_reference(ctx, NULL, receiver, &method, true, &bound) ||
        !source_requirement_forward(ctx, (XrXirInstruction){.op=XR_XIR_CALL_INDIRECT,
            .type=target->result, .immediate=bound.id})) return false;
    *output = index;
    return true;
}

static bool source_class_witnesses(SourceContext *ctx) {
    uint32_t *witnesses = NULL;
    if (!source_class_overrides(ctx, &witnesses)) return false;
    if (!witnesses) return true;
    SourceEmissionScope saved = source_emission_scope(ctx);
    for (uint32_t r = 0; r < ctx->implementations.count; ++r) {
        if (!(r % 64) && !source_request_poll(ctx, NULL)) return false;
        const XrXirImplementation *record = &ctx->implementations.records[r];
        XrXirImplementationBinding *bindings = (XrXirImplementationBinding *)record->bindings;
        for (uint32_t b = 0; b < record->binding_count; ++b) {
            if (b && !(b % 64) && !source_request_poll(ctx, NULL)) return false;
            uint32_t slot = bindings[b].function;
            if (!witnesses[slot]) continue;
            if (witnesses[slot] == UINT32_MAX && !source_dispatch_witness(ctx, slot, &witnesses[slot])) return false;
            bindings[b].function = witnesses[slot];
        }
    }
    source_emission_restore(ctx, &saved);
    source_release_private(witnesses);
    return true;
}
