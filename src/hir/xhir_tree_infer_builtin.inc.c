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

static XrHirTypeId call_builtin(HirTyper *t, XrHirId node, XrHirDefId target) {
    XrHirTextId name = def_at(t, target)->name;
    const XrCoreIntrinsicDesc *known = xr_core_intrinsic_by_source_name(text_at(t, name), strlen(text_at(t, name)));
    XrHirTypeId unit = scalar(XR_XIR_UNIT), string = scalar(XR_XIR_STRING), any = HIR_FREE;
    XrHirTypeId integers = xr_hir_pool_of(t->tree, XR_XIR_TYPE_RECEIVER, scalar(XR_XIR_I64));
    switch (known ? known->id : XR_CORE_BUILTIN_NONE) {
    case XR_CORE_BUILTIN_ASSERT: case XR_CORE_BUILTIN_EXPECT: {
        const HirListed listed = {{"cond", "msg"}, {scalar(XR_XIR_BOOL), string}, 2, 1, false};
        (void)read_listed(t, node, &listed, 0);
        return gives(t, unit, known->id == XR_CORE_BUILTIN_ASSERT ? scalar(XR_XIR_NEVER) :
            prelude_type(t, "TestFailure", NULL, 0));
    }
    case XR_CORE_BUILTIN_EXPECT_EQUAL: { /* `expectEqual<T>(actual: T, expected: T, message: string)` */
        XrHirTypeId same = scalar((XrXirType)XR_XIR_TYPE_PARAMETER_BASE);
        const HirListed listed = {{"actual", "expected", "message"}, {same, same, string}, 3, 2, false};
        HirBinder binder = {{0}, 1};
        HirPieces pieces = open_listed(t, node, &listed);
        solve_pieces(t, &pieces, &binder, 0, 0);
        close_pieces(t, &pieces);
        return gives(t, unit, prelude_type(t, "TestFailure", NULL, 0));
    }
    case XR_CORE_BUILTIN_EXPECT_THROWS: {
        const HirListed listed = {{"action", "message"}, {any, string}, 2, 1, false};
        (void)read_listed(t, node, &listed, 0);
        return gives(t, unit, prelude_type(t, "TestFailure", NULL, 0));
    }
    case XR_CORE_BUILTIN_PRINT: {
        const HirListed listed = {{NULL}, {any}, 1, 0, true};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, unit);
    }
    case XR_CORE_BUILTIN_LEN: {
        const HirListed listed = {{NULL}, {any}, 1, 1, false};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, scalar(XR_XIR_I64));
    }
    default: break;
    }
    if (names(t, name, "produce")) {
        const HirListed listed = {{NULL}, {scalar(XR_XIR_I64), any}, 2, 2, false};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, integers);
    }
    const HirListed listed = {{NULL}, {names(t, name, "merge") ? array_of(t, integers) : any}, 1, 1, false};
    (void)read_listed(t, node, &listed, 0);
    return names(t, name, "merge") ? gives_plain(t, integers) :
        names(t, name, "typeName") ? gives_plain(t, string) : 0;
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

static XrHirTypeId unit_callback(HirTyper *t) {
    return xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER,
        .result = XR_XIR_UNIT, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED});
}

/* What a native function writes, seen from the module that names it. */
static XrHirTypeId library_term(HirTyper *t, XrHirDefId native, XrNativeTypeTerm term) {
    switch (term) {
    case XR_NATIVE_TERM_BUFFER_REF: return neighbour_type(t, native, "Buffer");
    case XR_NATIVE_TERM_PATH: return neighbour_type(t, native, "Path");
    case XR_NATIVE_TERM_UNIT_CALLBACK: return unit_callback(t);
    default: return term_type(t, 0, term);
    }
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
    const XrNativeCallableDeclaration *known = xr_native_callable_by_name(name);
    XrHirTypeId string = scalar(XR_XIR_STRING);
    if (known) {
        HirListed listed = listed_native(known->member);
        for (uint32_t i = 0; i < listed.count; ++i)
            listed.types[i] = library_term(t, native, known->member->parameters[i].type);
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, library_term(t, native, known->member->result));
    }
    if (!strcmp(name, "withSliceMut"))
        return call_scoped_slice(t, node, native);
    if (!strcmp(name, "__taskLocalCurrent")) {
        const HirListed listed = {{NULL}, {HIR_FREE}, 1, 1, false};
        return gives_plain(t, read_listed(t, node, &listed, 0));
    }
    if (!strcmp(name, "__jsonStringMapFromArrays")) {
        const HirListed listed = {{NULL}, {array_of(t, string), array_of(t, string)}, 2, 2, false};
        (void)read_listed(t, node, &listed, 0);
        return gives_plain(t, xr_hir_pool_pair(t->tree, XR_XIR_TYPE_MAP, string, string));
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
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, self);
    if (!node || !member->parameter_count)
        return false;
    XrHirTypeId element = xr_hir_type_id(node->element), value = xr_hir_type_id(node->result);
    XrHirTypeId index = scalar(XR_XIR_I64), truth = scalar(XR_XIR_BOOL), unit = scalar(XR_XIR_UNIT);
    switch (member->parameters[0].type) {
    case XR_NATIVE_TERM_CALLBACK_MAP: *output = (HirCallback){{element, index}, 2, 0, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_PREDICATE_INDEXED: *output = (HirCallback){{element, index}, 2, truth, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_VISIT: *output = (HirCallback){{element, index}, 2, unit, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_PREDICATE: *output = (HirCallback){{element, 0}, 1, truth, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_KEY_VALUE_VISIT: *output = (HirCallback){{element, value}, 2, unit, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_ELEMENT_VISIT: *output = (HirCallback){{element, 0}, 1, unit, false}; return true;
    case XR_NATIVE_TERM_CALLBACK_REDUCE: *output = (HirCallback){{0, element}, 2, 0, true}; return true;
    default:
        *output = (HirCallback){{element, element}, 2, index, false};
        return member->operation == XR_NATIVE_OPERATION_ARRAY_SORT;
    }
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
                xr_hir_pool_is(t->tree, shape->parameters[i], XR_XIR_TYPE_CALLABLE), &parameters[i]);
        wanted = known ? xr_hir_pool_add(t->tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_CALLABLE,
            .element = XR_XIR_NEVER, .result = shape->result ? xr_hir_type_of(shape->result) : XR_XIR_UNIT,
            .parameters = count ? parameters : NULL, .parameter_count = count}) : 0;
        t->open_result = wanted && !shape->result;
    }
    XrHirTypeId given = read_piece(t, pieces, at, wanted);
    t->open_result = false;
    if (shape->result)
        given = settle_piece(t, at, wanted);
    const XrXirTypeNode *found = xr_hir_pool_node(t->tree, given);
    return found && found->kind == XR_XIR_TYPE_CALLABLE ? xr_hir_type_id(found->result) : 0;
}

static XrHirTypeId call_with_callback(HirTyper *t, XrHirId node, XrHirTypeId self,
    const XrNativeMemberDeclaration *member, HirCallback shape) {
    const HirListed listed = listed_native(member);
    bool folds = member->operation == XR_NATIVE_OPERATION_ARRAY_REDUCE;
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
    if (callback != UINT32_MAX)
        given = !folds || shape.result ? infer_callback(t, &pieces, callback, &shape) :
            place_piece(t, &pieces, callback, 0);
    close_pieces(t, &pieces);
    if (folds && !shape.result)
        return 0;
    if (member->operation == XR_NATIVE_OPERATION_ARRAY_MAP)
        return gives_plain(t, given ? array_of(t, given) : 0);
    return gives_plain(t, folds ? shape.result : term_type(t, self, member->result));
}

/* ---- Members of built-in types ---- */

/* The errors of a native member that declares some. */
static XrHirTypeId native_error(HirTyper *t, XrHirTypeId self, const XrNativeMemberDeclaration *member) {
    const XrXirTypeNode *node = xr_hir_pool_node(t->tree, self);
    if (!strstr(member->signature, "throws("))
        return scalar(XR_XIR_NEVER);
    switch (member->operation) {
    case XR_NATIVE_OPERATION_STRING_FROM_UTF8: return prelude_type(t, "Utf8Error", NULL, 0);
    case XR_NATIVE_OPERATION_STRING_SPLIT: case XR_NATIVE_OPERATION_STRING_REPLACE:
    case XR_NATIVE_OPERATION_STRING_REPLACE_ALL: return prelude_type(t, "StringPatternError", NULL, 0);
    case XR_NATIVE_OPERATION_I64_PARSE: case XR_NATIVE_OPERATION_F64_PARSE: case XR_NATIVE_OPERATION_BOOL_PARSE:
        return prelude_type(t, "NumberParseError", NULL, 0);
    case XR_NATIVE_OPERATION_TASK_TIMEOUT: {
        XrHirTypeId late = prelude_type(t, "Timeout", NULL, 0);
        if (!node || !late || node->result == XR_XIR_NEVER)
            return node ? late : 0;
        XrXirType members[] = {node->result, xr_hir_type_of(late)};
        return node->result == XR_XIR_ERROR ? scalar(XR_XIR_ERROR) :
            xr_hir_pool_union(t->tree, XR_XIR_TYPE_UNION, members, 2);
    }
    case XR_NATIVE_OPERATION_TASK_ALL: case XR_NATIVE_OPERATION_TASK_FIRST:
    case XR_NATIVE_OPERATION_ITERATOR_HAS_NEXT: case XR_NATIVE_OPERATION_ITERATOR_NEXT:
    case XR_NATIVE_OPERATION_ITERATOR_NTH: return node ? xr_hir_type_id(node->result) : 0;
    default: return 0;
    }
}

/* The table writes i64 for these, and they keep the width of the integer. */
static bool keeps_width(XrNativeOperation operation) {
    return operation == XR_NATIVE_OPERATION_INTEGER_BYTESWAP || operation == XR_NATIVE_OPERATION_INTEGER_ROTATE_LEFT ||
        operation == XR_NATIVE_OPERATION_INTEGER_ROTATE_RIGHT;
}

static XrHirTypeId call_native(HirTyper *t, XrHirId node, XrHirTypeId self, const XrNativeMemberDeclaration *member) {
    HirCallback shape;
    if (!member->is_static && callback_of(t, self, member, &shape) &&
        (member->operation != XR_NATIVE_OPERATION_ARRAY_SORT || argument_count(t, node)))
        return call_with_callback(t, node, self, member, shape);
    HirListed listed = listed_native(member);
    for (uint32_t i = 0; i < listed.count; ++i) {
        const XrNativeParameter *parameter = &member->parameters[i];
        listed.types[i] = term_type(t, self, parameter->type);
        /* A memory order that may be left out is asked for as an optional. */
        if (parameter->optional && parameter->type == XR_NATIVE_TERM_ORDERING)
            listed.types[i] = xr_hir_pool_optional(t->tree, listed.types[i]);
    }
    (void)read_listed(t, node, &listed, 0);
    return gives(t, keeps_width(member->operation) ? self : term_type(t, self, member->result),
        native_error(t, self, member));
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
    return gives(t, term_type(t, task, member->result), native_error(t, task, member));
}

static XrHirTypeId call_json(HirTyper *t, XrHirId node, XrHirTextId name, XrHirTypeId wanted);

/* `Type.member(...)` of a built-in type or namespace. */
static XrHirTypeId call_static(HirTyper *t, XrHirId node, XrHirDefId owner, XrHirTypeId wanted) {
    XrHirId callee = child_of(t, node, 0), object = child_of(t, callee, 0);
    XrHirTextId name = member_row(t, callee)->name, type_name = def_at(t, owner)->name;
    const char *text = text_at(t, name);
    if (names(t, type_name, "JSON"))
        return call_json(t, node, name, wanted);
    if (names(t, type_name, "Coro") && !strcmp(text, "yield"))
        return gives_plain(t, scalar(XR_XIR_UNIT));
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
    return gives_plain(t, type);
}

#include "xhir_tree_infer_json.inc.c"
