/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_names.inc.c - Compare resolved names with the compiler's own answer
 *
 * KEY CONCEPT:
 *   The compiler records where each used name is written and where it was
 *   declared. A tree reference at the same place must lead to the same place.
 *   A member of a value whose type the tree does not know waits for it: that
 *   is counted apart and is no answer.
 */
typedef struct DumpPlace {
    uint32_t module, line, column;
    XrHirDefId definition; /* zero where the tree has none */
    XrHirId call;          /* the call this name is the callee of */
    bool waits;            /* a member of a value without a type */
} DumpPlace;

static int compare_places(const void *a, const void *b) {
    const DumpPlace *x = a, *y = b;
    if (x->module != y->module)
        return x->module < y->module ? -1 : 1;
    if (x->line != y->line)
        return x->line < y->line ? -1 : 1;
    return x->column < y->column ? -1 : x->column > y->column;
}

/* Every place where the tree resolved a written name, in code or in a type. */
static size_t collect_places(const DumpProgram *program, DumpPlace *places) {
    const XrHirTreeView *view = program->view;
    size_t count = 0;
    for (uint32_t m = 0; m < view->module_count; ++m) {
        uint32_t first = view->modules[m].first_node - 1;
        XrHirId call = 0, callee = 0;
        for (uint32_t i = first; i < first + view->modules[m].node_count; ++i) {
            const XrHirNode *node = &view->nodes[i];
            bool field = node->kind == XR_HIR_NODE_FIELD;
            /* A callee is numbered right after its call. */
            if (node->kind == XR_HIR_NODE_CALL && node->count) {
                call = i + 1;
                callee = view->links[node->first];
            }
            if (node->kind == XR_HIR_NODE_AGGREGATE || node->kind == XR_HIR_NODE_VARIANT ||
                node->kind == XR_HIR_NODE_VARIANT_SHAPE)
                for (uint32_t f = 0; node->data && f + 1 < node->count; ++f) {
                    /* The compiler places a written field at its value. */
                    const XrHirMemberName *named = &view->members[node->data - 1 + f];
                    XrHirId value = view->links[node->first + f + 1];
                    if (named->line)
                        places[count++] = (DumpPlace){m, named->line, named->column, named->target, 0, false};
                    if (value && view->spans[value - 1].line)
                        places[count++] = (DumpPlace){m, view->spans[value - 1].line, view->spans[value - 1].column,
                            named->target, 0, false};
                }
            /* A comparison names its callee at the token between the two operands. */
            if (node->kind == XR_HIR_NODE_BINARY && node->operator_call && view->spans[i].line) {
                const XrHirCall *op = &view->calls[node->operator_call - 1];
                places[count++] = (DumpPlace){m, view->spans[i].line, view->spans[i].column,
                    op->target, i + 1, false};
            }
            /* `name<T>` is placed where the whole expression begins. */
            if (node->kind == XR_HIR_NODE_SPECIALIZE && view->spans[i].line)
                places[count++] = (DumpPlace){m, view->spans[i].line, view->spans[i].column,
                    view->nodes[view->links[node->first] - 1].kind == XR_HIR_NODE_REFERENCE ?
                        view->nodes[view->links[node->first] - 1].data : 0, 0, false};
            /* `super.m()` names a method of the base class. */
            if (node->kind == XR_HIR_NODE_SUPER && node->member) {
                const XrHirMemberName *named = &view->members[node->member - 1];
                places[count++] = (DumpPlace){m, named->line, named->column, named->target,
                    callee == i + 1 ? call : 0, false};
            }
            if (!field && node->kind != XR_HIR_NODE_REFERENCE && node->kind != XR_HIR_NODE_THIS &&
                node->kind != XR_HIR_NODE_NAME)
                continue;
            const XrHirMemberName *member = node->member && !(node->flags & XR_HIR_FLAG_MARKED) ?
                &view->members[node->member - 1] : NULL;
            if (member && !member->line)
                member = NULL;
            uint32_t line = member ? member->line : view->spans[i].line;
            uint32_t column = member ? member->column : view->spans[i].column;
            if (line)
                places[count++] = (DumpPlace){m, line, column, !field ? node->data : node->member ?
                    view->members[node->member - 1].target : 0, callee == i + 1 ? call : 0,
                    field && !view->nodes[view->links[node->first] - 1].type};
        }
        first = view->modules[m].first_type - 1;
        for (uint32_t i = first; i < first + view->modules[m].type_count; ++i)
            if (view->types[i].target && view->types[i].range.line)
                places[count++] = (DumpPlace){m, view->types[i].range.line, view->types[i].range.column,
                    view->types[i].target, 0, false};
    }
    qsort(places, count, sizeof(*places), compare_places);
    return count;
}

static uint32_t matching_module(const DumpProgram *program, const XrXirSourceView *source, uint32_t module) {
    for (uint32_t m = 0; m < program->view->module_count; ++m)
        if (!strcmp(program->modules[m].name, source->modules[module].identity))
            return m;
    return UINT32_MAX;
}

static bool starts_at(const XrHirSpan *span, XrXirSourceRange range) {
    return range.line > 0 && span->line == (uint32_t)range.line && span->column == (uint32_t)range.column;
}

/* The compiler places a receiver at its method, a construction at `init` and a
 * loop variable at its loop. */
static bool leads_to(const XrHirTreeView *view, XrHirDefId definition, uint32_t module, XrXirSourceRange range,
    XrXirSourceRange name) {
    const XrHirDefinition *row = &view->definitions[definition - 1];
    if (row->module != module)
        return false;
    if (row->kind == XR_HIR_DEF_RECEIVER)
        row = &view->definitions[row->parent - 1];
    if (row->kind >= XR_HIR_DEF_CLASS && row->kind <= XR_HIR_DEF_ENUM)
        for (XrHirDefId member = row->first; member; member = view->definitions[member - 1].next)
            if (view->definitions[member - 1].kind == XR_HIR_DEF_CONSTRUCTOR &&
                starts_at(&view->definitions[member - 1].range, range))
                return true;
    const XrHirSpan *span = row->range.line || !row->node ? &row->range : &view->spans[row->node - 1];
    return starts_at(span, range) || starts_at(span, name);
}

/* `len(x)` may run a method of x and a template may run toString. The
 * compiler chose those from a type; the source does not name them there. */
static bool is_spelled(const XrModuleSpec *spec, XrXirSourceRange at, const char *name) {
    const char *line = spec->source_text;
    for (int i = 1; line && i < at.line; ++i) {
        line = strchr(line, '\n');
        line = line ? line + 1 : NULL;
    }
    if (!line)
        return true;
    size_t length = strlen(name), width = strcspn(line, "\n");
    if (at.column > 0)
        return (size_t)at.column - 1 + length <= width && !memcmp(line + at.column - 1, name, length);
    for (size_t i = 0; i + length <= width; ++i)
        if (!memcmp(line + i, name, length))
            return true;
    return false;
}

/* The tree keeps what `module.Name` names as a type, and not the module. */
static bool qualifies_type(const XrHirTreeView *view, uint32_t module, XrXirSourceRange at) {
    const uint32_t first = view->modules[module].first_type - 1, count = view->modules[module].type_count;
    for (uint32_t i = first; i < first + count; ++i) {
        const XrHirTypeSyntax *type = &view->types[i];
        if (type->target && type->line == (uint32_t)at.line && type->column == (uint32_t)at.column &&
            (type->range.line != type->line || type->range.column != type->column))
            return true;
    }
    return false;
}

static void compare_references(DumpProgram *program, const XrXirSourceView *source, const DumpPlace *places,
    size_t count, const uint32_t *modules, const XrXirSourceSyntaxView *syntax) {
    DumpTotals *totals = program->totals;
    for (uint32_t i = 0; i < source->reference_count; ++i) {
        const XrXirSourceReference *use = &source->references[i];
        if (!use->target)
            continue;
        const XrXirSourceDeclaration *declared = &source->declarations[use->target - 1];
        XrXirSourceRange written = syntax->references[i], name = syntax->declarations[use->target - 1].name;
        /* A selector is an import statement and not a use. */
        if (use->access == XR_XIR_SOURCE_IMPORT_SELECTOR || written.line <= 0 ||
            declared->range.line <= 0 || modules[use->range.module] == UINT32_MAX ||
            modules[declared->range.module] == UINT32_MAX)
            continue;
        ++totals->names;
        DumpPlace key = {modules[use->range.module], (uint32_t)written.line, (uint32_t)written.column, 0, 0, false};
        const DumpPlace *found = bsearch(&key, places, count, sizeof(*places), compare_places);
        /* Names inside a template share one written place. */
        while (found && found > places && !compare_places(found - 1, &key))
            --found;
        XrHirDefId reached = 0;
        bool agreed = false, waiting = false;
        for (const DumpPlace *at = found; at && at < places + count && !agreed && !compare_places(at, &key); ++at) {
            waiting |= at->waits;
            /* The compiler names the import or what it imports. */
            XrHirDefId next = 0;
            for (XrHirDefId step = at->definition; step && !agreed; step = next) {
                next = program->view->definitions[step - 1].target;
                reached = step;
                agreed = leads_to(program->view, step, modules[declared->range.module], declared->range, name);
            }
        }
        totals->agreed += agreed;
        totals->waiting += waiting && !agreed;
        if (waiting && !agreed && program->options->waiting)
            printf("%s: %s at %s:%d:%d follows a value without a type\n", program->path, declared->name,
                program->modules[key.module].name, written.line, written.column);
        if (agreed || waiting)
            continue;
        const XrHirDefinition *target = reached ? &program->view->definitions[reached - 1] : NULL;
        /* The method can have the name of the built-in function that runs it. */
        bool built_in = target && target->kind == XR_HIR_DEF_BUILTIN_FUNCTION &&
            declared->kind == XR_XIR_SOURCE_FUNCTION && declared->parent &&
            source->declarations[declared->parent - 1].kind == XR_XIR_SOURCE_TYPE;
        if (built_in || (!found && qualifies_type(program->view, key.module, written)) || !is_spelled(&program->graph->specs[key.module], written, declared->name)) {
            ++totals->implied;
            continue;
        }
        uint64_t *counter = found ? &totals->disagreed : &totals->absent;
        if (++*counter > DUMP_EXAMPLE_LIMIT)
            continue;
        printf("%s: %s: %s at %s:%d:%d is declared at %d:%d", program->path, found ? "different" : "absent",
            declared->name, program->modules[key.module].name, written.line, written.column,
            declared->range.line, declared->range.column);
        if (target)
            printf(", the tree says %s at %u:%u", xr_hir_def_kind_name(target->kind), target->range.line,
                target->range.column);
        putchar('\n');
    }
}

/* The compiler counts a receiver as the first parameter and writes UINT32_MAX
 * for a spread that fills several. */
static bool same_arguments(const XrHirTreeView *view, const XrHirCall *call, uint32_t count,
    const XrXirSourceCall *known) {
    if (!call->fits || count != known->argument_count)
        return false;
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t parameter = view->arguments[call->first_argument + a].parameter, formal = known->argument_formals[a];
        if (parameter && formal != UINT32_MAX && parameter + known->signature.receiver_count != formal + 1)
            return false;
    }
    return true;
}

/* A template may call toString on the value of a call written at the same
 * place. Only the call of the same declaration has the same arguments. */
static bool calls_target(const DumpProgram *program, XrHirDefId callable, const XrXirSourceView *source,
    uint32_t reference, const uint32_t *modules, const XrXirSourceSyntaxView *syntax) {
    uint32_t target = source->references[reference].target;
    if (!target)
        return true;
    const XrXirSourceDeclaration *declared = &source->declarations[target - 1];
    if (declared->range.line <= 0 || modules[declared->range.module] == UINT32_MAX)
        return true;
    for (XrHirDefId step = callable; step; step = program->view->definitions[step - 1].target)
        if (leads_to(program->view, step, modules[declared->range.module], declared->range,
                syntax->declarations[target - 1].name))
            return true;
    return false;
}

/* `string(value)` stands for a call of the `toString` that the value has. */
static bool is_built_in(const XrHirTreeView *view, const XrHirCall *call) {
    return call->target && view->definitions[call->target - 1].kind == XR_HIR_DEF_BUILTIN_TYPE;
}

static void compare_calls(DumpProgram *program, const XrXirSourceView *source, const XrXirSourceCalls *calls,
    const DumpPlace *places, size_t count, const uint32_t *modules, const XrXirSourceSyntaxView *syntax) {
    const XrHirTreeView *view = program->view;
    DumpTotals *totals = program->totals;
    for (uint32_t i = 0; calls && i < calls->count; ++i) {
        const XrXirSourceCall *known = &calls->items[i];
        if (!known->argument_binding_known || known->reference == UINT32_MAX ||
            modules[known->range.module] == UINT32_MAX)
            continue;
        XrXirSourceRange written = syntax->references[known->reference];
        DumpPlace key = {modules[known->range.module], (uint32_t)written.line, (uint32_t)written.column, 0, 0, false};
        const DumpPlace *found = written.line > 0 ?
            bsearch(&key, places, count, sizeof(*places), compare_places) : NULL;
        while (found && found > places && !compare_places(found - 1, &key))
            --found;
        bool compared = false, agreed = false, waiting = false, elsewhere = false;
        for (const DumpPlace *at = found; at && at < places + count && !agreed && !compare_places(at, &key); ++at) {
            const XrHirNode *node = at->call ? &view->nodes[at->call - 1] : NULL;
            bool binary = node && node->kind == XR_HIR_NODE_BINARY;
            const XrHirCall *call = node ? &view->calls[(binary ? node->operator_call : node->data) - 1] : NULL;
            if (call && (call->callable || is_built_in(view, call)) &&
                !calls_target(program, call->callable, source, known->reference, modules, syntax)) {
                elsewhere = true;
                continue;
            }
            compared |= call != NULL;
            waiting |= at->waits;
            agreed = call && same_arguments(view, call, binary ? node->count : node->count - 1, known);
        }
        totals->calls_implied += elsewhere && !compared;
        if (!compared)
            continue;
        ++totals->calls;
        totals->calls_agreed += agreed;
        totals->calls_waiting += waiting && !agreed;
        if (!agreed && !waiting && ++totals->calls_disagreed <= DUMP_EXAMPLE_LIMIT)
            printf("%s: other arguments: the call at %s:%d:%d\n", program->path, program->modules[key.module].name,
                written.line, written.column);
    }
}

/* What the compiler made of the program: its checked code, or its refusal. */
static void print_packet(DumpProgram *program, const XrXirArtifact *checked,
    const XrXirSourceDiagnostic *diagnostic) {
    if (!program->accepted)
        printf("refused %d %d:%d %s: %s\n", (int)diagnostic->status, diagnostic->line, diagnostic->column,
            program->path, diagnostic->message);
    else if (dump_checked(checked, program->path, program->options->functions) != XR_XIR_OK)
        ++program->totals->malformed;
}

static void check_names(DumpProgram *program) {
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirSourceFailure failure = {0};
    XrCompilerSession *session = NULL;
    uint64_t start = xr_time_monotonic_ns();
    if (xr_compile_session_new(program->resources, &session) == XR_COMPILE_RESOURCE_OK) {
        /* Of the entries that check a file, this one also keeps the calls. */
        XrXirSourceRequest entry = {.session = session, .entry_path = program->paths.entry,
            .authority = xr_source_authority_entry(program->authority), .context = &program->context,
            .stdlib_path = program->paths.stdlib, .lockfile = xr_source_authority_lockfile(program->authority),
            .linkage_kind = XR_XIR_PROGRAM, .target = xr_xir_target_host()};
        XrXirSourceCorpusRequest request = {.entry = &entry};
        program->accepted =
            xr_xir_compile_source_check_corpus(&request, &result, &diagnostic, &failure) == XR_XIR_OK;
    }
    program->totals->check_ns += xr_time_monotonic_ns() - start;
    if (program->options->packets)
        print_packet(program, result.checked, &diagnostic);
    if (program->accepted && (program->options->packets || program->options->facts))
        print_facts(program, result.snapshot);
    if (program->accepted && program->options->names) {
        ++program->totals->accepted;
        program->totals->accepted_unresolved += program->view->unresolved_count;
        if (program->view->unresolved_count)
            print_unresolved(program);
        const XrXirSourceView *source = xr_xir_compile_source_snapshot_view(result.snapshot);
        const XrXirSourceSyntaxView *syntax = xr_xir_compile_source_snapshot_syntax(result.snapshot);
        DumpPlace *places = NULL;
        uint32_t *modules = NULL;
        /* One place for a node or a type, two for a named field. */
        size_t limit = (size_t)program->view->node_count + program->view->type_count +
            program->view->member_count * (size_t)2;
        if (source && syntax &&
            xr_compile_resources_calloc(program->resources, limit, sizeof(*places), (void **)&places) ==
                XR_COMPILE_RESOURCE_OK &&
            xr_compile_resources_calloc(program->resources, source->module_count, sizeof(*modules),
                (void **)&modules) == XR_COMPILE_RESOURCE_OK) {
            for (uint32_t m = 0; m < source->module_count; ++m)
                modules[m] = matching_module(program, source, m);
            size_t count = collect_places(program, places);
            compare_references(program, source, places, count, modules, syntax);
            compare_calls(program, source, xr_xir_compile_source_snapshot_calls(result.snapshot), places, count,
                modules, syntax);
            compare_types(program, source, modules);
        } else {
            ++program->totals->malformed;
        }
        xr_compile_resources_free(modules);
        xr_compile_resources_free(places);
    }
    xr_xir_compile_source_result_free(&result);
    xr_xir_compile_source_failure_free(&failure);
    xr_compile_session_free(session);
}
