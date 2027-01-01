/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_infer_builtin.inc.c - Calls of what the language itself supplies
 *
 * KEY CONCEPT:
 *   Built-in functions, the constructors and static members of built-in types,
 *   the functions of the JSON namespace and the native functions a library
 *   names have no declaration in the program. Their signatures stand here or
 *   in the native declaration table.
 */

/* Ends a built-in call: the errors it lets out and the type it gives. */
static XrHirTypeId gives(HirTyper *t, XrHirTypeId type, XrHirTypeId error) {
    t->raised = error;
    return type;
}

static XrHirTypeId gives_plain(HirTyper *t, XrHirTypeId type) {
    return gives(t, type, scalar(XR_XIR_NEVER));
}

static uint32_t argument_count(HirTyper *t, XrHirId node) {
    return node_at(t, node)->count - 1;
}

/* ---- Functions without an owner ---- */

/* The checks come with the library module that declares how they fail. */
static XrHirTypeId check_failure(HirTyper *t, XrHirTextId name) {
    const XrCoreIntrinsicDesc *known = xr_core_intrinsic_by_source_name(text_at(t, name), strlen(text_at(t, name)));
    return known && known->category == XR_CORE_INTRINSIC_CATEGORY_ASSERTION ?
        prelude_type(t, "TestFailure", NULL, 0) : 0;
}

/* The parameters of a check. The last one is what it says when it fails, and a
 * call may leave it out. */
static HirListed listed_check(const XrCoreIntrinsicDesc *known, XrHirTypeId compared) {
    HirListed listed = {.count = 0};
    const char *const *names = xr_core_intrinsic_parameter_names(known->id, &listed.count);
    XR_DCHECK(listed.count && listed.count <= HIR_LISTED_LIMIT, "a check has parameters");
    for (uint32_t p = 0; p < listed.count; ++p) {
        listed.names[p] = names[p];
        listed.types[p] = p + 1 < listed.count ? compared : scalar(XR_XIR_STRING);
    }
    listed.required = listed.count - 1;
    return listed;
}
/* The same once the call tells what it compares, for whoever shows the call. */
static XrHirTypeId gives_check(HirTyper *t, XrHirId node, HirListed listed, XrHirTypeId compared,
    XrHirTypeId failure) {
    for (uint32_t p = 0; p + 1 < listed.count; ++p) listed.types[p] = compared;
    if (t->tree->input.describe && open_formals(t, node_at(t, node)->data, listed.count)) {
        XrHirTypeId *row = HIR_ROWS(CALL_TYPES, XrHirTypeId) +
            HIR_ROWS(CALLS, XrHirCall)[node_at(t, node)->data - 1].first_formal;
        memcpy(row, listed.types, listed.count * sizeof(*row));
        row[listed.count] = scalar(XR_XIR_UNIT);
    }
    return gives(t, scalar(XR_XIR_UNIT), failure);
}

/* A receiver of a stream, and what one receive of it answers. */
static XrHirTypeId stream_of(HirTyper *t, XrHirTypeId element) {
    (void)prelude_type(t, "Recv", &element, 1);
    return xr_hir_pool_of(t->tree, XR_XIR_TYPE_RECEIVER, element);
}

static XrHirTypeId call_builtin(HirTyper *t, XrHirId node, XrHirDefId target) {
    XrHirTextId name = def_at(t, target)->name;
    const XrCoreIntrinsicDesc *known = xr_core_intrinsic_by_source_name(text_at(t, name), strlen(text_at(t, name)));
    XrHirTypeId unit = scalar(XR_XIR_UNIT), string = scalar(XR_XIR_STRING), any = HIR_FREE;
    const bool asserts = known && known->id == XR_CORE_BUILTIN_ASSERT;
    XrHirTypeId failure = asserts ? scalar(XR_XIR_NEVER) : check_failure(t, name);
    switch (known ? known->id : XR_CORE_BUILTIN_NONE) {
    case XR_CORE_BUILTIN_ASSERT: case XR_CORE_BUILTIN_EXPECT: {
        const HirListed listed = listed_check(known, scalar(XR_XIR_BOOL));
        (void)read_listed(t, node, &listed, 0);
        return gives_check(t, node, listed, scalar(XR_XIR_BOOL), failure);
    }
    case XR_CORE_BUILTIN_EXPECT_EQUAL: { /* `expectEqual<T>(a: T, b: T, msg: string)` */
        XrHirTypeId same = scalar((XrXirType)XR_XIR_TYPE_PARAMETER_BASE);
        const HirListed listed = listed_check(known, same);
        HirBinder binder = {{0}, 1};
        HirPieces pieces = open_listed(t, node, &listed);
        solve_pieces(t, &pieces, &binder, 0, 0);
        close_pieces(t, &pieces);
        keep_types(t, node, &binder);
        needs_comparison(t, binder.with[0], false, 0);
        if (compares_elements(t, binder.with[0])) library_function(t, XR_HIR_LIBRARY_EQUAL);
        shows_unequal(t, binder.with[0]);
        return gives_check(t, node, listed, binder.with[0], failure);
    }
    case XR_CORE_BUILTIN_EXPECT_THROWS: {
        const HirListed listed = listed_check(known, any);
        const XrHirTypeId given = read_listed(t, node, &listed, 0);
        const XrXirTypeNode *action = xr_hir_pool_node(t->tree, given);
        if (action && action->kind == XR_XIR_TYPE_CALLABLE) {
            const HirBinder binder = {{xr_hir_type_id(action->result), xr_hir_type_id(action->element)}, 2};
            keep_types(t, node, &binder);
        }
        return gives_check(t, node, listed, given, failure);
    }
    case XR_CORE_BUILTIN_PRINT: {
        const HirListed listed = {{NULL}, {any}, 1, 0, true};
        (void)read_listed(t, node, &listed, 0);
        shows_children(t, node, 1);
        return gives_plain(t, unit);
    }
    case XR_CORE_BUILTIN_LEN: {
        const HirListed listed = {{NULL}, {any}, 1, 1, false};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, scalar(XR_XIR_I64));
    }
    default: break;
    }
    if (names(t, name, "typeName")) {
        const HirListed listed = {{NULL}, {any}, 1, 1, false};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, string);
    }
    if (names(t, name, "produce")) {
        const HirListed listed = {{NULL}, {scalar(XR_XIR_I64), any}, 2, 2, false};
        const XrXirTypeNode *source = xr_hir_pool_node(t->tree, read_listed(t, node, &listed, 1));
        bool pulled = source && source->kind == XR_XIR_TYPE_ITERATOR;
        return gives_plain(t, pulled ? stream_of(t, xr_hir_type_id(source->element)) : 0);
    }
    if (names(t, name, "merge")) { /* `merge<T>(sources: Array<Receiver<T>>)` */
        XrHirTypeId source = xr_hir_pool_of(t->tree, XR_XIR_TYPE_RECEIVER, scalar((XrXirType)XR_XIR_TYPE_PARAMETER_BASE));
        const HirListed listed = {{NULL}, {array_of(t, source)}, 1, 1, false};
        HirBinder binder = {{0}, 1};
        HirPieces pieces = open_listed(t, node, &listed);
        solve_pieces(t, &pieces, &binder, 0, 0);
        close_pieces(t, &pieces);
        return gives_plain(t, binder.with[0] ? stream_of(t, binder.with[0]) : 0);
    }
    infer_arguments(t, node, 0);
    return 0;
}

/* ---- Native functions of a library ---- */

/* What a native declaration says of its parameters, all but their types. */
static HirListed listed_native(const XrNativeMemberDeclaration *member) {
    HirListed listed = {.count = member->parameter_count};
    XR_DCHECK(member->parameter_count <= HIR_LISTED_LIMIT, "a native function has few parameters");
    for (uint32_t i = 0; i < listed.count; ++i) {
        const XrNativeParameter *parameter = &member->parameters[i];
        listed.names[i] = parameter->name;
        listed.rest |= parameter->variadic;
        if (listed.required == i && !parameter->optional && !parameter->variadic)
            ++listed.required;
    }
    return listed;
}

/* A name the module of a native function knows. */
static XrHirTypeId neighbour_type(HirTyper *t, XrHirDefId native, const char *name) {
    XrHirTextId text = xr_hir_tree_intern(t->tree, name, strlen(name));
    XrHirDefId found = subject_of(t, xr_hir_tree_name_find(t->tree, def_at(t, native)->parent, text));
    return found ? applied_type(t, found, NULL, 0) : 0;
}

static XrHirTypeId call_scoped_slice(HirTyper *t, XrHirId node, XrHirDefId native) {
    XrHirTypeId bytes = xr_hir_pool_of(t->tree, XR_XIR_TYPE_MUT_SLICE, scalar(XR_XIR_U8));
    XrHirTypeId start = xr_hir_pool_of(t->tree, XR_XIR_TYPE_MUT_PTR, scalar(XR_XIR_U8));
    const HirListed listed = {{NULL}, {start, scalar(XR_XIR_I64), neighbour_type(t, native, "Buffer"), HIR_FREE},
        4, 4, false};
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, read_listed(t, node, &listed, 3));
    bool fits = bytes && found && found->kind == XR_XIR_TYPE_CALLABLE && found->parameter_count == 1 &&
        found->parameters[0].type == xr_hir_type_of(bytes);
    return gives(t, scalar(XR_XIR_UNIT), fits ? xr_hir_type_id(found->element) : 0);
}

static XrHirTypeId call_library(HirTyper *t, XrHirId node, XrHirDefId native) {
    const char *name = text_at(t, def_at(t, native)->name);
    if (!strcmp(name, "withSliceMut"))
        return call_scoped_slice(t, node, native);
    if (!strcmp(name, "__taskLocalCurrent")) {
        const HirListed listed = {{NULL}, {HIR_FREE}, 1, 1, false};
        return gives_plain(t, read_listed(t, node, &listed, 0));
    }
    if (!strcmp(name, "__weakUpgrade")) {
        const HirListed listed = {{NULL}, {HIR_FREE}, 1, 1, false};
        const XrXirTypeNode *weak = xr_hir_pool_node(t->tree, read_listed(t, node, &listed, 0));
        const bool known = weak && weak->kind == XR_XIR_TYPE_NOMINAL && weak->nominal.argument_count == 1;
        return gives_plain(t, known ? xr_hir_pool_of(t->tree, XR_XIR_TYPE_NULLABLE,
            xr_hir_type_id(weak->nominal.arguments[0])) : 0);
    }
    /* The compiler expands this one in place, so the table leaves it out. */
    if (!strcmp(name, "__contextCapture"))
        return gives_plain(t, scalar(XR_XIR_I64));
    infer_arguments(t, node, 0);
    return 0;
}

/* A call whose callee is an ordinary expression. */
static XrHirTypeId call_supplied(HirTyper *t, XrHirId node) {
    const XrHirNode *callee = node_at(t, child_of(t, node, 0));
    XrHirDefId named = callee->kind == XR_HIR_NODE_REFERENCE ? subject_of(t, callee->data) : 0;
    if (def_at(t, named)->kind == XR_HIR_DEF_NATIVE)
        return call_library(t, node, named);
    return call_value(t, node, infer_child(t, node, 0, HIR_FREE));
}

/* ---- Functions a collection calls back ---- */

/* The parameters a callback gets, as many of them as it takes. */
typedef struct HirCallback {
    XrHirTypeId parameters[2];
    uint32_t count;
    XrHirTypeId result; /* zero when the callback says it */
    bool takes_first;   /* the callback owns its first argument */
} HirCallback;

static bool callback_of(HirTyper *t, XrHirTypeId self, const XrNativeMemberDeclaration *member, HirCallback *output) {
    const XrNativeShape *row = xr_native_shape(member->parameter_count ? member->parameters[0].type : 0);
    if (row->kind != XR_NATIVE_SHAPE_FUNCTION)
        return false;
    *output = (HirCallback){.count = row->count - 1u, .takes_first = row->detail & 1u,
        .result = declared_type(t, self, 0, row->parts[row->count - 1])};
    for (uint32_t i = 0; i < output->count; ++i)
        output->parameters[i] = declared_type(t, self, 0, row->parts[i]);
    return true;
}

/* What the callback gives for each element, or zero when that is not known. */
static XrHirTypeId infer_callback(HirTyper *t, const HirPieces *pieces, uint32_t at, const HirCallback *shape) {
    XrHirId callback = piece_node(t, at);
    XrHirTypeId wanted = HIR_FREE;
    if (node_at(t, callback)->kind == XR_HIR_NODE_CLOSURE) {
        XrXirCallableParameter parameters[2];
        uint32_t count = parameters_of(t, node_at(t, callback)->data).count;
        bool known = count <= shape->count;
        for (uint32_t i = 0; known && i < count; ++i)
            known = callable_parameter(t, shape->parameters[i], !i && shape->takes_first ? XR_PARAM_MOVE : XR_PARAM_READ,
                xr_hir_pool_is(t->tree, shape->parameters[i], XR_XIR_TYPE_CALLABLE) &&
                    !xr_xir_type_is_c_callable(&t->tree->pool, xr_hir_type_of(shape->parameters[i])), &parameters[i]);
        wanted = known ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE,
            .element = XR_XIR_NEVER, .result = shape->result ? xr_hir_type_of(shape->result) : XR_XIR_UNIT,
            .parameters = count ? parameters : NULL, .parameter_count = count}) : 0;
        t->open_result = wanted && !shape->result;
    }
    XrHirTypeId given = read_piece(t, pieces, at, wanted);
    t->open_result = false;
    given = settle_piece(t, at, shape->result ? wanted : given);
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, given);
    return found && found->kind == XR_XIR_TYPE_CALLABLE ? xr_hir_type_id(found->result) : 0;
}

/* A member that the language writes runs a function of its library file: the
 * brief one for a callback that leaves out its last parameter, or for a call
 * without the callback. The function sees what the receiver is made of, and
 * then what the call itself decides. */
static void runs_function(HirTyper *t, XrHirId node, const XrNativeMemberDeclaration *member, bool brief,
    XrHirTypeId self, XrHirTypeId own) {
    XrHirId callee = child_of(t, node, 0);
    if (!member->function || !healthy(t))
        return;
    XrHirDefId found = library_file(t, member->library, brief && member->brief ? member->brief : member->function);
    member_row(t, callee)->target = found;
    const XrXirTypeNode *made = xr_hir_pool_node(t->tree, self);
    HirBinder binder = {{made ? xr_hir_type_id(made->element) : 0}, own_parameters(t, found)};
    if (binder.count > 1 && made && made->kind == XR_XIR_TYPE_MAP)
        binder.with[1] = xr_hir_type_id(made->result);
    else if (binder.count > 1)
        binder.with[1] = own;
    keep_types(t, node, &binder);
    binds_comparisons(t, found, &binder);
    if (brief && made && made->kind == XR_XIR_TYPE_ARRAY && !strcmp(member->name, "sort"))
        needs_comparison(t, binder.with[0], true, 0);
}

static XrHirTypeId call_with_callback(HirTyper *t, XrHirId node, XrHirTypeId self,
    const XrNativeMemberDeclaration *member, HirCallback shape) {
    const HirListed listed = listed_native(member);
    /* A fold hands the last result to the next call. */
    bool folds = xr_native_shape_is(xr_native_shape(member->parameters[0].type)->parts[0], XR_NATIVE_SHAPE_OWN);
    HirPieces pieces = open_listed(t, node, &listed);
    uint32_t callback = UINT32_MAX;
    XrHirTypeId given = shape.result;
    /* A fold gives what its initial value is, wherever that is written. */
    for (uint32_t i = pieces.first; i < pieces.first + pieces.count && healthy(t); ++i) {
        if (piece_at(t, i)->parameter == 1)
            callback = i;
        else
            given = place_piece(t, &pieces, i, folds ? HIR_FREE : 0);
    }
    if (folds)
        shape.parameters[0] = shape.result = given;
    /* Keep the result written or inferred by a comparison function. The
     * caller can then explain an integer result at the callback itself. */
    if (xr_hir_pool_is(t->tree, self, XR_XIR_TYPE_ARRAY) && !strcmp(member->name, "sort"))
        shape.result = 0;
    if (callback != UINT32_MAX)
        given = !folds || shape.result ? infer_callback(t, &pieces, callback, &shape) :
            place_piece(t, &pieces, callback, 0);
    XrHirId value = callback == UINT32_MAX ? 0 : piece_node(t, callback);
    const XrXirTypeNode *taken = callback == UINT32_MAX ? NULL :
        xr_hir_pool_node(t->tree, value ? node_at(t, value)->type : piece_at(t, callback)->actual);
    bool brief = !member->parameters[0].optional && taken && taken->kind == XR_XIR_TYPE_CALLABLE &&
        taken->parameter_count < shape.count;
    close_pieces(t, &pieces);
    runs_function(t, node, member, brief, self, folds ? shape.result : given);
    if (folds && !shape.result)
        return 0;
    return gives_plain(t, declared_type(t, self, folds ? shape.result : given, member->result));
}

/* ---- Members of built-in types ---- */

static XrHirTypeId native_error(HirTyper *t, XrHirTypeId self, const XrNativeMemberDeclaration *member) {
    return member->error ? declared_type(t, self, 0, member->error) : scalar(XR_XIR_NEVER);
}

/* Whether the type is the one that a library declares for every program. */
static bool is_named(HirTyper *t, XrHirTypeId type, const char *name) {
    const XrHirDefId definition = xr_hir_pool_definition(t->tree, type);
    return definition && names(t, def_at(t, definition)->name, name) && library_definition(t, name) == definition;
}

static const XrNativeParameter *form_parameters(const XrNativeMemberDeclaration *member, uint32_t form) {
    return form ? member->forms[form - 1].parameters : member->parameters;
}

/* Whether the forms of a member declare different types for a parameter. */
static bool forms_differ(const XrNativeMemberDeclaration *member, uint32_t parameter) {
    for (uint32_t form = 1; form <= member->form_count; ++form)
        if (member->forms[form - 1].parameters[parameter].type != member->parameters[parameter].type)
            return true;
    return false;
}

/* Whether an argument has the type that a form declares for it. A function that
 * the call writes learns its types from the form, so it fits any function. */
static bool fits_form(HirTyper *t, XrHirId argument, XrHirTypeId given, uint32_t type) {
    const XrNativeShape *shape = xr_native_shape(type);
    if (shape->kind == XR_NATIVE_SHAPE_FUNCTION)
        return node_at(t, argument)->kind == XR_HIR_NODE_CLOSURE || xr_hir_pool_is(t->tree, given, XR_XIR_TYPE_CALLABLE);
    return shape->kind == XR_NATIVE_SHAPE_NAMED ? is_named(t, given, shape->name) :
        given && given == declared_type(t, 0, 0, type);
}

/* A member whose function follows the types of the arguments. One that has the
 * type of no form keeps none, and the member then runs nothing. */
static XrHirTypeId call_with_forms(HirTyper *t, XrHirId node, XrHirTypeId self, const XrNativeMemberDeclaration *member) {
    HirListed listed = listed_native(member);
    for (uint32_t i = 0; i < listed.count; ++i)
        listed.types[i] = forms_differ(member, i) ? HIR_FREE : declared_type(t, self, 0, member->parameters[i].type);
    HirPieces pieces = open_listed(t, node, &listed);
    const uint32_t end = pieces.first + pieces.count;
    uint32_t left = (2u << member->form_count) - 1, written = 0; /* bit 0 of `left` is the member itself */
    for (uint32_t i = pieces.first; i < end && healthy(t); ++i) {
        if (piece_at(t, i)->formal == HIR_FREE && node_at(t, piece_node(t, i))->kind == XR_HIR_NODE_CLOSURE)
            written = i + 1;
        else
            (void)place_piece(t, &pieces, i, piece_at(t, i)->formal);
    }
    for (uint32_t p = 1; p <= listed.count && left; ++p) {
        for (uint32_t i = pieces.first; i < end && healthy(t); ++i) {
            const HirPiece piece = *piece_at(t, i);
            if (piece.parameter != p || piece.formal != HIR_FREE)
                continue;
            for (uint32_t form = 0; form <= member->form_count; ++form)
                if (!fits_form(t, piece_node(t, i), piece.actual, form_parameters(member, form)[p - 1].type))
                    left &= ~(1u << form);
            if (!left)
                (void)set_type(t, piece_node(t, i), 0);
        }
    }
    uint32_t form = 0;
    while (left && !(left & 1u << form))
        ++form;
    XrHirDefId found = 0;
    if (form)
        found = library_file(t, member->forms[form - 1].library, member->forms[form - 1].function);
    else if (left && member->function)
        found = library_file(t, member->library, member->function);
    if (written) {
        const uint32_t parameter = piece_at(t, written - 1)->parameter;
        const HirParameters takes = parameters_of(t, found);
        (void)place_piece(t, &pieces, written - 1, parameter < takes.count ?
            value_type(t, node_at(t, takes.nodes[parameter])->data) : HIR_FREE);
        if (!left)
            (void)set_type(t, piece_node(t, written - 1), 0);
    }
    close_pieces(t, &pieces);
    if (left)
        member_row(t, child_of(t, node, 0))->target = found;
    return gives(t, declared_type(t, self, 0, member->result), native_error(t, self, member));
}

static XrHirTypeId call_native(HirTyper *t, XrHirId node, XrHirTypeId self, const XrNativeMemberDeclaration *member) {
    HirCallback shape = {0};
    const bool calls_back = !member->is_static && callback_of(t, self, member, &shape);
    const bool brief = calls_back && member->parameters[0].optional && !argument_count(t, node);
    if (calls_back && !brief)
        return call_with_callback(t, node, self, member, shape);
    if (member->form_count)
        return call_with_forms(t, node, self, member);
    HirListed listed = listed_native(member);
    for (uint32_t i = 0; i < listed.count; ++i) {
        const XrNativeParameter *parameter = &member->parameters[i];
        listed.types[i] = declared_type(t, self, 0, parameter->type);
        /* A memory order that may be left out is asked for as an optional. */
        if (parameter->optional && xr_native_shape_is(parameter->type, XR_NATIVE_SHAPE_NAMED))
            listed.types[i] = xr_hir_pool_optional(t->tree, listed.types[i]);
    }
    (void)read_listed(t, node, &listed, 0);
    runs_function(t, node, member, brief, self, 0);
    if (xr_hir_pool_is(t->tree, self, XR_XIR_TYPE_ARRAY) && !strcmp(member->name, "join"))
        uses_library(t, XR_HIR_LIBRARY_TEXT, xr_hir_pool_element(t->tree, self));
    return gives(t, declared_type(t, self, 0, member->result), native_error(t, self, member));
}

/* The members of a raw pointer, which no native declaration lists. */
static XrHirTypeId call_on_pointer(HirTyper *t, XrHirId node, XrHirTypeId self, XrHirTextId name) {
    XrHirTypeId element = xr_hir_pool_element(t->tree, self), count = scalar(XR_XIR_I64);
    HirListed listed = {.count = 0};
    XrHirTypeId result = 0;
    if (names(t, name, "offset")) {
        listed = (HirListed){{NULL}, {count}, 1, 1, false};
        result = self;
    } else if (names(t, name, "copyFromNonOverlapping")) {
        listed = (HirListed){{NULL}, {xr_hir_pool_of(t->tree, XR_XIR_TYPE_PTR, element), count}, 2, 2, false};
        result = scalar(XR_XIR_UNIT);
    } else if (names(t, name, "deref")) {
        result = element;
    }
    (void)read_listed(t, node, &listed, 0);
    return gives_plain(t, result);
}

/* ---- Static members ---- */

/* A built-in type or namespace an expression names. */
static XrHirDefId named_builtin(HirTyper *t, XrHirId node) {
    const XrHirNode *row = node_at(t, node);
    XrHirDefId named = row->kind == XR_HIR_NODE_REFERENCE ? subject_of(t, row->data) :
        row->kind == XR_HIR_NODE_TYPE_NAME && row->data ? subject_of(t, syntax_at(t, row->data)->target) : 0;
    uint32_t kind = def_at(t, named)->kind;
    return kind == XR_HIR_DEF_BUILTIN_TYPE || kind == XR_HIR_DEF_BUILTIN_NAMESPACE ? named : 0;
}

/* Runs a call or a function value on a thread of its own. */
static XrHirTypeId call_spawn(HirTyper *t, XrHirId node) {
    const HirListed listed = {{NULL}, {HIR_FREE}, 1, 1, false};
    XrHirId body = child_of(t, node, 1);
    XrHirTypeId type = read_listed(t, node, &listed, 0);
    node_at(t, node)->flags |= XR_HIR_FLAG_THREAD;
    if (node_at(t, body)->kind != XR_HIR_NODE_CALL) {
        const XrXirTypeNode *function = xr_hir_pool_node(t->tree, type);
        type = function && function->kind == XR_XIR_TYPE_CALLABLE ? xr_hir_type_id(function->result) : 0;
    }
    return gives_plain(t, type ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_TASK,
        .element = xr_hir_type_of(type), .result = XR_XIR_NEVER, .flags = XR_XIR_TASK_THREAD}) : 0);
}

/* `Task.all([a, b])`, `Task.first([a, b])` and `Task.timeout(a, 100)` learn the
 * task type from their first argument. */
static XrHirTypeId call_on_tasks(HirTyper *t, XrHirId node, const XrNativeMemberDeclaration *member) {
    HirListed listed = listed_native(member);
    listed.types[0] = HIR_FREE;
    listed.types[1] = scalar(XR_XIR_I64);
    XrHirTypeId tasks = read_listed(t, node, &listed, 0);
    XrHirTypeId task = member->operation == XR_NATIVE_OPERATION_TASK_TIMEOUT ? tasks :
        xr_hir_pool_is(t->tree, tasks, XR_XIR_TYPE_ARRAY) ? xr_hir_pool_element(t->tree, tasks) : 0;
    if (!xr_hir_pool_is(t->tree, task, XR_XIR_TYPE_TASK))
        return 0;
    return gives(t, declared_type(t, task, 0, member->result), native_error(t, task, member));
}

static XrHirTypeId call_json(HirTyper *t, XrHirId node, XrHirTextId name, XrHirTypeId wanted);

/* `Type.member(...)` of a built-in type or namespace. */
static XrHirTypeId call_static(HirTyper *t, XrHirId node, XrHirDefId owner, XrHirTypeId wanted) {
    XrHirId callee = child_of(t, node, 0), object = child_of(t, callee, 0);
    XrHirTextId name = member_row(t, callee)->name, type_name = def_at(t, owner)->name;
    const char *text = text_at(t, name);
    if (names(t, type_name, "JSON"))
        return call_json(t, node, name, wanted);
    if (names(t, type_name, "Thread") && !strcmp(text, "spawn"))
        return call_spawn(t, node);
    XrHirTypeId self = node_at(t, object)->kind == XR_HIR_NODE_TYPE_NAME ?
        written_type(t, node_at(t, object)->data) : applied_type(t, owner, NULL, 0);
    if (!strcmp(text, "null") && (names(t, type_name, "Ptr") || names(t, type_name, "MutPtr")))
        return gives_plain(t, self);
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_name(text_at(t, type_name));
    const XrNativeMemberDeclaration *member = native ? xr_native_declaration_member(native, text) : NULL;
    if (member && member->is_static && member->is_method) {
        member_row(t, callee)->native_type = native->id;
        member_row(t, callee)->native = member->id;
        if (native->id == XR_NATIVE_DECLARATION_TASK && member->parameter_count)
            return call_on_tasks(t, node, member);
        if (native->id == XR_NATIVE_DECLARATION_ARRAY && !self)
            self = without_optional(t, wanted);
        return call_native(t, node, self == HIR_FREE ? 0 : self, member);
    }
    infer_arguments(t, node, 0);
    return 0;
}

/* ---- Constructors ---- */

/* Both ends of a new channel. */
static bool is_channel_pair(HirTyper *t, XrHirTypeId type) {
    const XrXirTypeNode *pair = xr_hir_pool_node(t->tree, type);
    return pair && pair->kind == XR_XIR_TYPE_TUPLE && pair->parameter_count == 2 &&
        xr_hir_pool_is(t->tree, xr_hir_type_id(pair->parameters[0].type), XR_XIR_TYPE_SENDER) &&
        xr_hir_pool_is(t->tree, xr_hir_type_id(pair->parameters[1].type), XR_XIR_TYPE_RECEIVER);
}

/* `Array<T>(...)`, `Atomic(x)` and the like. `type` is zero when the source
 * does not write what the type is made of. */
static XrHirTypeId call_built(HirTyper *t, XrHirId node, XrHirDefId target, XrHirTypeId type, XrHirTypeId wanted) {
    XrHirTextId name = def_at(t, target)->name;
    XrHirTypeId place = without_optional(t, wanted), number = scalar(XR_XIR_I64);
    HirListed listed = {{NULL}, {HIR_FREE}, 1, 1, false}; /* a scalar converts any value */
    if (names(t, name, "Channel")) {
        listed.names[0] = "capacity";
        listed.types[0] = number;
        listed.required = 0;
        (void)read_listed(t, node, &listed, 0);
        type = type ? type : place == HIR_FREE ? 0 : place;
        return gives_plain(t, is_channel_pair(t, type) ? type : 0);
    }
    if (names(t, name, "Atomic")) {
        type = type ? type : xr_hir_pool_is(t->tree, place, XR_XIR_TYPE_ATOMIC) ? place : 0;
        if (type)
            listed.types[0] = xr_hir_pool_element(t->tree, type);
        XrHirTypeId held = read_listed(t, node, &listed, 0);
        return gives_plain(t, type ? type : xr_hir_pool_of(t->tree, XR_XIR_TYPE_ATOMIC, held));
    }
    if (names(t, name, "Set")) {
        type = type ? type : xr_hir_pool_is(t->tree, place, XR_XIR_TYPE_SET) ? place : 0;
        if (type)
            listed.types[0] = array_of(t, xr_hir_pool_element(t->tree, type));
        listed.required = 0;
        XrHirTypeId given = read_listed(t, node, &listed, 0);
        return gives_plain(t, type ? type : xr_hir_pool_is(t->tree, given, XR_XIR_TYPE_ARRAY) ?
            xr_hir_pool_of(t->tree, XR_XIR_TYPE_SET, xr_hir_pool_element(t->tree, given)) : 0);
    }
    if (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_ARRAY)) {
        listed.types[0] = type;
        listed.required = 0;
        if (argument_count(t, node) && node_at(t, child_of(t, node, 1))->kind != XR_HIR_NODE_ARRAY)
            listed = (HirListed){{NULL}, {number, xr_hir_pool_element(t->tree, type)}, 2, 1, false};
    } else if (xr_hir_pool_is(t->tree, type, XR_XIR_TYPE_MAP)) {
        listed.types[0] = type;
        listed.required = 0;
    }
    (void)read_listed(t, node, &listed, 0);
    if (is_scalar(type, XR_XIR_STRING))
        shows_children(t, node, 1);
    return gives_plain(t, type);
}

#include "xhir_tree_infer_json.inc.c"
