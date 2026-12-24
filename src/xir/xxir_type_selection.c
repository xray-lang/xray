/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_selection.c - Library functions chosen by their type arguments
 *
 * KEY CONCEPT:
 *   Two types are compared as views, so neither has to exist in the other's
 *   table. Fitting a form is the same walk, except that a parameter of the
 *   form takes whatever stands in its place.
 */
#include "xxir_type_selection.h"
#include "../base/xchecks.h"
#include "../types/xty_pool.h"
#include "../types/xty_receive_control.h"

enum { TYPE_VIEW_DEPTH = 128, TYPE_VIEW_STEPS = 1 << 20 };

typedef struct TypeViewWalk {
    XirTypeSelected *binding; /* what the parameters of the left type take */
    uint32_t steps;
    XrXirStatus status;
} TypeViewWalk;

static bool type_view_same(TypeViewWalk *walk, XirTypeView left, XirTypeView right, uint32_t depth);

static XirTypeView type_view_resolve(XirTypeView view) {
    uint32_t parameter = (uint32_t)view.type - XR_XIR_TYPE_PARAMETER_BASE;
    if (!xr_xir_type_is_parameter(view.type) || parameter >= view.argument_count)
        return view;
    return (XirTypeView){.types = view.argument_types, .type = view.arguments[parameter]};
}

static XirTypeView type_view_part(XirTypeView view, XrXirType type) {
    view.type = type;
    return view;
}

static bool type_view_bind(TypeViewWalk *walk, uint32_t parameter, XirTypeView actual, uint32_t depth) {
    XirTypeSelected *binding = walk->binding;
    if (parameter >= binding->count) {
        walk->status = XR_XIR_BAD_STRUCTURE;
        return false;
    }
    XirTypeView *bound = &binding->arguments[parameter];
    if (!bound->types) {
        *bound = actual;
        return true;
    }
    TypeViewWalk again = {.steps = walk->steps, .status = walk->status};
    bool same = type_view_same(&again, *bound, actual, depth + 1);
    walk->steps = again.steps;
    walk->status = again.status;
    return same;
}

static bool type_view_parts(TypeViewWalk *walk, XirTypeView left, const XrXirTypeNode *a, XirTypeView right,
    const XrXirTypeNode *b, uint32_t depth) {
    if (a->kind != b->kind || a->flags != b->flags || a->parameter_count != b->parameter_count ||
        a->nominal.declaration != b->nominal.declaration || a->nominal.argument_count != b->nominal.argument_count)
        return false;
    if (!type_view_same(walk, type_view_part(left, a->element), type_view_part(right, b->element), depth) ||
        !type_view_same(walk, type_view_part(left, a->result), type_view_part(right, b->result), depth))
        return false;
    for (uint32_t n = 0; n < a->nominal.argument_count; ++n)
        if (!type_view_same(walk, type_view_part(left, a->nominal.arguments[n]),
                type_view_part(right, b->nominal.arguments[n]), depth))
            return false;
    /* The members of a data union stand in the order of their own table. */
    bool members = a->kind == XR_XIR_TYPE_DATA_UNION;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(a); ++p) {
        bool found = false;
        for (uint32_t q = members ? 0 : p; !found && q < (members ? a->parameter_count : p + 1); ++q) {
            found = a->parameters[p].mode == b->parameters[q].mode &&
                a->parameters[p].escaping == b->parameters[q].escaping &&
                type_view_same(walk, type_view_part(left, a->parameters[p].type),
                    type_view_part(right, b->parameters[q].type), depth);
            if (walk->status != XR_XIR_OK)
                return false;
        }
        if (!found)
            return false;
    }
    return true;
}

static bool type_view_same(TypeViewWalk *walk, XirTypeView left, XirTypeView right, uint32_t depth) {
    if (depth > TYPE_VIEW_DEPTH || ++walk->steps > TYPE_VIEW_STEPS)
        walk->status = XR_XIR_BUDGET;
    if (walk->status != XR_XIR_OK)
        return false;
    right = type_view_resolve(right);
    if (walk->binding && xr_xir_type_is_parameter(left.type))
        return type_view_bind(walk, (uint32_t)left.type - XR_XIR_TYPE_PARAMETER_BASE, right, depth);
    left = type_view_resolve(left);
    if (left.types == right.types && !left.argument_count && !right.argument_count && !walk->binding)
        return left.type == right.type;
    const XrXirTypeNode *a = xr_xir_type_node(left.types, left.type), *b = xr_xir_type_node(right.types, right.type);
    if (!a || !b)
        return !a && !b && left.type == right.type;
    return type_view_parts(walk, left, a, right, b, depth + 1);
}

XR_FUNC XrXirStatus xir_type_view_same(XirTypeView left, XirTypeView right, bool *same) {
    TypeViewWalk walk = {.status = XR_XIR_OK};
    *same = type_view_same(&walk, left, right, 0);
    return walk.status;
}

/* The first row of the function, or the row count. */
static uint32_t type_selection_first(const XrXirDeclarations *declarations, uint32_t function) {
    uint32_t low = 0, high = declarations->type_selection_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (declarations->type_selections[middle].function < function)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

XR_FUNC bool xir_type_selection_applies(const XrXirDeclarations *declarations, uint32_t function) {
    if (!declarations || !declarations->type_selection_count)
        return false;
    uint32_t first = type_selection_first(declarations, function);
    return first < declarations->type_selection_count && declarations->type_selections[first].function == function;
}

/* The part of a form that stands for argument `at` of `count`. */
static XrXirType type_selection_part(const XrXirTypes *types, XrXirType form, uint32_t at, uint32_t count) {
    if (count == 1)
        return form;
    const XrXirTypeNode *tuple = xr_xir_tuple_signature(types, form);
    return tuple && tuple->parameter_count == count ? tuple->parameters[at].type : XR_XIR_UNIT;
}

XR_FUNC XrXirStatus xir_type_selection_find(const XrXirDeclarations *declarations, const XrXirTypes *types,
    uint32_t function, const XirTypeView *arguments, uint32_t count, XrCompileRequestControl *control,
    XirTypeSelected *output) {
    output->row = NULL;
    output->count = 0;
    uint32_t polled = 0;
    if (!xir_type_selection_applies(declarations, function))
        return XR_XIR_OK;
    for (uint32_t r = type_selection_first(declarations, function); r < declarations->type_selection_count &&
         declarations->type_selections[r].function == function; ++r) {
        const XrXirTypeSelection *row = &declarations->type_selections[r];
        XrXirStatus status = xir_receive_step(control, &polled);
        if (status != XR_XIR_OK)
            return status;
        if (row->implementation == function)
            continue;
        output->count = xr_xir_type_span(types, row->form);
        if (output->count > XIR_TYPE_SELECTION_BINDERS)
            return XR_XIR_BUDGET;
        for (uint32_t p = 0; p < output->count; ++p)
            output->arguments[p].types = NULL;
        TypeViewWalk walk = {.binding = output, .status = XR_XIR_OK};
        bool fits = true;
        for (uint32_t a = 0; fits && a < count; ++a) {
            XirTypeView part = {.types = types, .type = type_selection_part(types, row->form, a, count)};
            fits = part.type && type_view_same(&walk, part, arguments[a], 0);
        }
        if (walk.status != XR_XIR_OK)
            return walk.status;
        if (fits) {
            output->row = row;
            return XR_XIR_OK;
        }
    }
    output->count = 0;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_type_selections_shape(const XrXirCompileContext *context,
    const XrXirDeclarations *declarations, uint32_t functions, XrCompileRequestControl *control) {
    uint32_t count = declarations->type_selection_count, polled = 0;
    if (!count != !declarations->type_selections)
        return XR_XIR_BAD_STRUCTURE;
    if (count > context->limits.instructions)
        return XR_XIR_BUDGET;
    for (uint32_t r = 0; r < count; ++r) {
        const XrXirTypeSelection *row = &declarations->type_selections[r];
        XrXirStatus status = xir_receive_step(control, &polled);
        if (status != XR_XIR_OK)
            return status;
        if (row->function >= functions || row->implementation >= functions ||
            (row->function == row->implementation && row->form != XR_XIR_UNIT) || (r && row[-1].function > row->function))
            return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}

/* Only a plain function is chosen, or stands for one. */
static bool type_selection_plain(const XrXirModule *module, uint32_t function) {
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    const XrXirFunction *body = &module->functions[function];
    return !identity->nominal_owner && !identity->capture_owner && !identity->capture_count &&
        !identity->native_callable && !identity->test_role &&
        identity->promises == (XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_DECLARED_NO_SUSPEND) &&
        !body->escaping_parameter_count && !body->consume_parameter_count;
}

static XrXirStatus type_selection_row(const XrXirModule *module, const XrXirTypeSelection *row) {
    const XrXirFunction *function = &module->functions[row->function], *made = &module->functions[row->implementation];
    uint32_t count = module->generics ? module->generics[row->function].parameter_count : 0;
    uint32_t binders = module->generics ? module->generics[row->implementation].parameter_count : 0;
    if (!count || count > XIR_TYPE_SELECTION_BINDERS || binders > XIR_TYPE_SELECTION_BINDERS ||
        !type_selection_plain(module, row->function))
        return XR_XIR_BAD_STRUCTURE;
    if (row->function == row->implementation)
        return XR_XIR_OK;
    if (xr_xir_type_span(module->types, row->form) != binders ||
        !type_selection_plain(module, row->implementation) || function->parameter_count != made->parameter_count)
        return XR_XIR_BAD_STRUCTURE;
    XrXirType form[XIR_TYPE_SELECTION_BINDERS];
    for (uint32_t a = 0; a < count; ++a) {
        form[a] = type_selection_part(module->types, row->form, a, count);
        if (!form[a])
            return XR_XIR_BAD_TYPE;
    }
    /* Fitting the form has to say what every parameter of the body is. */
    XirTypeSelected own = {.count = binders};
    TypeViewWalk walk = {.binding = &own, .status = XR_XIR_OK};
    XirTypeView whole = {.types = module->types, .type = row->form};
    bool says = type_view_same(&walk, whole, whole, 0);
    for (uint32_t b = 0; b < binders; ++b)
        says = says && own.arguments[b].types;
    if (!says)
        return walk.status == XR_XIR_OK ? XR_XIR_BAD_TYPE : walk.status;
    for (uint32_t p = 0; p < function->parameter_count + 2; ++p) {
        XrXirType declared = p < function->parameter_count ? function->parameters[p] :
            p == function->parameter_count ? function->result : function->error_type;
        XrXirType actual = p < function->parameter_count ? made->parameters[p] :
            p == function->parameter_count ? made->result : made->error_type;
        bool same;
        XrXirStatus status = xir_type_view_same((XirTypeView){module->types, declared, module->types, form, count},
            (XirTypeView){.types = module->types, .type = actual}, &same);
        if (status != XR_XIR_OK || !same)
            return status == XR_XIR_OK ? XR_XIR_BAD_TYPE : status;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_type_selections_verify(const XrXirCompileContext *context, const XrXirModule *module,
    XrCompileRequestControl *control) {
    if (!module->declarations || !module->declarations->type_selection_count)
        return XR_XIR_OK;
    XrXirStatus status = xir_type_selections_shape(context, module->declarations, module->function_count, control);
    /* A closed program has made every choice. */
    if (status == XR_XIR_OK && module->stage == XR_XIR_LOWERED)
        status = XR_XIR_BAD_STAGE;
    uint32_t polled = 0;
    for (uint32_t r = 0; r < module->declarations->type_selection_count && status == XR_XIR_OK; ++r) {
        status = xir_receive_step(control, &polled);
        if (status == XR_XIR_OK)
            status = type_selection_row(module, &module->declarations->type_selections[r]);
    }
    return status;
}
