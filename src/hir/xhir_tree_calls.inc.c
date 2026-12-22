/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_calls.inc.c - What a call runs and which parameter each argument fills
 *
 * KEY CONCEPT:
 *   A call may stand before the declaration it names, so this runs once every
 *   declaration has its node. Arguments keep their written order, which is the
 *   order of evaluation. A parameter no argument names takes its default.
 */

#define HIR_ROWS(kind, type) ((type *)b->tree->tables[XR_HIR_TABLE_##kind].rows)

static XrHirDefId base_of(HirBuilder *b, XrHirDefId definition) {
    const XrHirDefinition *row = def_at(b, definition);
    XrHirSyntaxId base = row->signature ? HIR_ROWS(SIGNATURES, XrHirSignature)[row->signature - 1].base : 0;
    return base ? subject_of(b, type_at(b, base)->target) : 0;
}

/* `init` or the method `name` of a type, or of the nearest base that has it. */
static XrHirDefId member_to_run(HirBuilder *b, XrHirDefId type, XrHirTextId name) {
    for (uint32_t step = 0; type && step < HIR_LINK_LIMIT; ++step) {
        for (XrHirDefId at = def_at(b, type)->first; at; at = def_at(b, at)->next) {
            const XrHirDefinition *row = def_at(b, at);
            if (name ? row->kind == XR_HIR_DEF_METHOD && row->name == name : row->kind == XR_HIR_DEF_CONSTRUCTOR)
                return at;
        }
        type = base_of(b, type);
    }
    return 0;
}

static XrHirDefId callable_to_run(HirBuilder *b, const XrHirCall *call, const XrHirNode *callee) {
    uint32_t kind = def_at(b, call->target)->kind;
    if (call->form == XR_HIR_CALL_DIRECT)
        return kind == XR_HIR_DEF_FUNCTION || kind == XR_HIR_DEF_METHOD ? call->target : 0;
    if (call->form == XR_HIR_CALL_CONSTRUCT)
        return member_to_run(b, subject_of(b, call->target), 0);
    if (call->form != XR_HIR_CALL_SUPER)
        return 0;
    XrHirTextId method = callee->member ? HIR_ROWS(MEMBERS, XrHirMemberName)[callee->member - 1].name : 0;
    return member_to_run(b, base_of(b, call->target), method);
}

typedef struct HirParameters {
    const XrHirId *nodes;
    uint32_t count;
    bool rest; /* the last one takes every argument that is left */
} HirParameters;

static const XrHirDefinition *parameter_at(HirBuilder *b, const HirParameters *parameters, uint32_t at) {
    return def_at(b, node_at(b, parameters->nodes[at])->data);
}

static HirParameters parameters_of(HirBuilder *b, XrHirDefId callable) {
    const XrHirNode *function = node_at(b, def_at(b, callable)->node);
    if (function->kind != XR_HIR_NODE_FUNCTION || function->count < 2)
        return (HirParameters){0};
    HirParameters parameters = {HIR_ROWS(LINKS, XrHirId) + function->first + 2, function->count - 2, false};
    parameters.rest = parameters.count &&
        parameter_at(b, &parameters, parameters.count - 1)->flags & XR_HIR_DEF_REST;
    return parameters;
}

/* Gives every argument its parameter, or none when the call does not fit. A
 * spread takes as many parameters as its type has elements, so what it and the
 * positional arguments after it fill waits for that type. */
static bool bind_arguments(HirBuilder *b, const HirParameters *parameters, XrHirArgument *arguments,
    const XrHirId *values, uint32_t count) {
    uint32_t next = 0;
    bool named = false, spread = false;
    for (uint32_t a = 0; a < count; ++a) {
        bool spreads = node_at(b, values[a])->kind == XR_HIR_NODE_SPREAD;
        uint32_t at = next;
        if (arguments[a].label) {
            named = true;
            for (at = 0; at < parameters->count; ++at)
                if (parameter_at(b, parameters, at)->name == arguments[a].label)
                    break;
            if (spreads || at == parameters->count || (parameters->rest && at + 1 == parameters->count))
                return false;
            for (uint32_t before = 0; before < a; ++before)
                if (arguments[before].parameter == at + 1)
                    return false;
        } else if (named) {
            return false;
        } else {
            spread |= spreads;
            if (parameters->rest && at + 1 >= parameters->count)
                at = parameters->count - 1;
            else if (spread)
                continue;
            else
                ++next;
        }
        if (at >= parameters->count)
            return false;
        arguments[a].parameter = at + 1;
    }
    for (uint32_t p = next; !spread && p < parameters->count - parameters->rest; ++p) {
        bool given = HIR_ROWS(LINKS, XrHirId)[node_at(b, parameters->nodes[p])->first] != 0; /* a default */
        for (uint32_t a = 0; a < count && !given; ++a)
            given = arguments[a].parameter == p + 1;
        if (!given)
            return false;
    }
    return true;
}

static void bind_calls(HirBuilder *b) {
    uint32_t count = row_count(b, XR_HIR_TABLE_NODES);
    for (XrHirId node = 1; node <= count && healthy(b); ++node) {
        if (node % HIR_POLL_INTERVAL == 0 && b->input->control)
            fail(b, xr_compile_request_control_poll(b->input->control));
        const XrHirNode *row = node_at(b, node);
        if (row->kind != XR_HIR_NODE_CALL || !row->data || !row->count)
            continue;
        XrHirCall *call = &HIR_ROWS(CALLS, XrHirCall)[row->data - 1];
        const XrHirId *children = HIR_ROWS(LINKS, XrHirId) + row->first;
        call->callable = callable_to_run(b, call, node_at(b, children[0]));
        if (!call->callable)
            continue;
        HirParameters parameters = parameters_of(b, call->callable);
        XrHirArgument *arguments = row->count > 1 ? HIR_ROWS(ARGUMENTS, XrHirArgument) + call->first_argument : NULL;
        call->fits = bind_arguments(b, &parameters, arguments, children + 1, row->count - 1);
        for (uint32_t a = 0; !call->fits && a + 1 < row->count; ++a)
            arguments[a].parameter = 0;
    }
}

#undef HIR_ROWS
