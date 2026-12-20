/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_declarations.c - Bounded module graphs and owned declaration snapshots
 *
 * KEY CONCEPT:
 *   A single declaration validator defines closure, permissions and init order.
 */

#include "xxir_types.h"
#include "xxir_result_access_internal.h"
#include "xxir_internal.h"
#include "xxir_native_opaque.h"
#include "xxir_class_hierarchy_internal.h"
#include "xxir_class_method_internal.h"
#include "xxir_class_method_read_internal.h"
#include "xxir_class_stage_internal.h"
#include "xxir_receive_control.h"
#include "xxir_native_callable.h"
#include "xxir_effect_contract_internal.h"
#include "xxir_compile_memory.h"
#include "xxir_lower_control.h"
#include "xxir_type_scratch_internal.h"
#include "xxir_implementation.h"
#include "xxir_constant_key.h"
#include "xxir_hashable_internal.h"
#include "../base/xmalloc.h"
#include "../module/xmodule_identity_internal.h"
#include "../shared/xr_utf8_core.h"
#include <limits.h>


/* Types, identity metadata and signature structure precede this pass.  A
 * derived receiver is concrete; its prefix correspondence is checked against
 * the independently verified original declaration by provenance admission. */
XrXirStatus xr_xir_compile_method_signature_verify(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t index) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (!module || !budget || index >= module->function_count || !module->functions)
        return XR_XIR_BAD_STRUCTURE;
    if (!module->declarations) return XR_XIR_OK;
    if (!module->declarations->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    if (identity->capture_count > module->functions[index].parameter_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirParameterNames *names=xr_xir_parameter_names_find(module->declarations,
        XR_XIR_PARAMETER_FUNCTION,index,0);
    if (names && (names->parameter_offset>module->functions[index].parameter_count ||
        names->count!=module->functions[index].parameter_count-names->parameter_offset))
        return XR_XIR_BAD_STRUCTURE;

    if (identity->method_kind > XR_XIR_CONSTRUCTOR_FIELDS ||
        (!!identity->nominal_owner != (identity->method_kind != XR_XIR_NON_MEMBER)))
        return XR_XIR_BAD_STRUCTURE;
    if (!identity->nominal_owner) {
        if(!identity->native_callable)return XR_XIR_OK;
        XrXirStatus status=xir_native_callable_verify(module,index);
        if(status!=XR_XIR_OK || !xir_io_native_id(identity->native_callable))return status;
        const XrXirFunction *native=&module->functions[index];uint32_t field=0;
        const XirIoNativeContract *contract=xir_io_native_contract(identity->native_callable);
        for(uint32_t p=0;p<contract->paths;++p) {
            if(!xir_io_native_scope(module->declarations,module->types,index,module->function_count,
                native->parameters[p],&field))return XR_XIR_BAD_TYPE;
            status=xr_xir_compile_nominal_access(budget,module,index,native->parameters[p],field,XR_XIR_NOMINAL_READ);
            if(status!=XR_XIR_OK)return status;
        }
        return XR_XIR_OK;
    }
    const XrXirNominalTable *table = module->types ? module->types->nominals : NULL;
    uint32_t owner = identity->nominal_owner-1;
    if (!table || owner >= table->count || (!table->declarations && !table->identities))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t native_id=table->declarations?table->declarations[owner].native.native_id:table->identities[owner].native.native_id;
    if(xir_native_opaque_nominal(native_id))return XR_XIR_BAD_TYPE;
    if (identity->native_callable) return xir_native_callable_verify(module,index);
    if(identity->method_kind==XR_XIR_CONSTRUCTOR_FIELDS)return xir_compile_class_stage_signature(module,index,NULL);
    if (identity->method_kind == XR_XIR_MEMBER_HELPER || identity->method_kind==XR_XIR_MATERIALIZER) return XR_XIR_OK;
    uint32_t count = table->declarations ? table->declarations[owner].parameter_count : table->identities[owner].arity;
    if (!xir_effect_evidence_is_closed(module) && count > (module->generics ? module->generics[index].parameter_count : 0))
        return XR_XIR_BAD_TYPE;
    const XrXirFunction *function = &module->functions[index];
    XrXirType subject;
    if (identity->method_kind == XR_XIR_READ_METHOD) {
        if (!function->parameter_count || !function->parameters) return XR_XIR_BAD_TYPE;
        subject = function->parameters[0];
        /* A ref receiver is the caller's mutable cell of the owner value. */
        if (xr_xir_type_is_cell(module->types, subject)) subject = xr_xir_cell_element(module->types, subject);
    } else if (identity->method_kind == XR_XIR_CONSTRUCTOR) {
        subject = function->result;
    } else return XR_XIR_OK;
    const XrXirTypeNode *receiver = xr_xir_type_node(module->types,subject);
    if (!receiver || receiver->kind != XR_XIR_TYPE_NOMINAL ||
        receiver->nominal.declaration != owner || receiver->nominal.argument_count != count ||
        (count && !receiver->nominal.arguments)) return XR_XIR_BAD_TYPE;
    if (!xir_effect_evidence_is_closed(module)) {

        for (uint32_t a = 0; a < count; ++a)
            if (receiver->nominal.arguments[a] != (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE+a))
                return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}
static int module_name_compare(const XrXirSourceModule *a, const XrXirSourceModule *b) {
    uint32_t count = a->name_length < b->name_length ? a->name_length : b->name_length;
    int order = count ? memcmp(a->name, b->name, count) : 0;
    return order ? order : a->name_length < b->name_length ? -1 : a->name_length != b->name_length;
}
XR_FUNC bool xir_compile_module_known_foreign_package(const XrXirDeclarations *declarations,
    uint32_t origin, uint32_t target) {
    if (!declarations || !declarations->modules || origin >= declarations->module_count ||
        target >= declarations->module_count || origin == target) return false;
    const XrXirSourceModule *a = &declarations->modules[origin];
    const XrXirSourceModule *b = &declarations->modules[target];
    XrModuleIdentityOriginView left = {0}, right = {0};
    if (!xr_module_identity_origin_view(a->name, a->name_length, &left) ||
        !xr_module_identity_origin_view(b->name, b->name_length, &right)) return false;
    if (left.kind == XR_MODULE_IDENTITY_MEMORY || right.kind == XR_MODULE_IDENTITY_MEMORY) return false;
    return left.kind != right.kind || left.namespace_length != right.namespace_length ||
        memcmp(left.namespace_id, right.namespace_id, left.namespace_length);
}

XR_FUNC bool xr_xir_module_same_scope(const XrXirDeclarations *d, uint32_t from, uint32_t target) {
    if (!d || !d->modules || from >= d->module_count || target >= d->module_count) return false;
    uint32_t a = d->modules[from].lexical_scope, b = d->modules[target].lexical_scope;
    if (a > d->module_count || b > d->module_count) return false;
    if (a && d->modules[a - 1].lexical_scope) return false;
    if (b && d->modules[b - 1].lexical_scope) return false;
    return (a ? a - 1 : from) == (b ? b - 1 : target);
}
XR_FUNC XrXirStatus xr_xir_compile_declarations_active(const XrXirCompileContext *context,
    const XrXirDeclarations *d,uint32_t *order,uint8_t *active,uint32_t *count) {
    if(!xir_compile_context_valid(context) || !d || !d->module_count || !d->modules || !order || !active || !count || *count ||
        d->root_module>=d->module_count)return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=xr_xir_compile_declarations_order(context,d,order);
    if(status!=XR_XIR_OK)return status;
    active[d->root_module]=1;
    for(uint32_t i=d->module_count;i>0;--i) {

        uint32_t id=order[i-1];if(!active[id])continue;
        const XrXirSourceModule *module=&d->modules[id];
        for(uint32_t dep=0;dep<module->dependency_count;++dep) {

            active[module->dependencies[dep]]=1;
        }
    }
    for(uint32_t i=0;i<d->module_count;++i) {

        uint32_t id=order[i];if(active[id])order[(*count)++]=id;
    }
    return XR_XIR_OK;
}
bool xr_xir_module_imports(const XrXirDeclarations *d, uint32_t from, uint32_t target) {
    if (from == target) return true;
    const XrXirSourceModule *module = &d->modules[from];
    for (uint32_t i = 0; i < module->dependency_count; ++i)
        if (module->dependencies[i] == target) return true;
    return false;
}
#include "xxir_nominal_access.inc.c"
#include "xxir_type_bindings.inc.c"
typedef struct ModuleOrderNode {
    size_t first_user;
    uint32_t remaining;
} ModuleOrderNode;
typedef struct ModuleOrderEdge {
    size_t next;
    uint32_t user;
} ModuleOrderEdge;
typedef struct ModuleReadyQueue {
    const XrXirSourceModule *modules;
    uint32_t *items;
    uint32_t count;
} ModuleReadyQueue;

/* The next initializer is the smallest ready byte name, with the original
 * ordinal breaking ties for callers that use ordering before verification. */
static bool module_ready_before(const ModuleReadyQueue *ready, uint32_t a, uint32_t b) {
    int comparison = module_name_compare(&ready->modules[a], &ready->modules[b]);
    return comparison < 0 || (comparison == 0 && a < b);
}
static void module_ready_push(ModuleReadyQueue *ready, uint32_t module) {
    uint32_t child = ready->count++;
    while (child) {
        uint32_t parent = (child - 1) / 2;
        if (!module_ready_before(ready, module, ready->items[parent])) break;
        ready->items[child] = ready->items[parent];
        child = parent;
    }
    ready->items[child] = module;
}
static uint32_t module_ready_pop(ModuleReadyQueue *ready) {
    XR_DCHECK(ready->count, "Ready queue contains a module");
    uint32_t first = ready->items[0];
    uint32_t last = ready->items[--ready->count];
    uint32_t parent = 0;
    while (parent < ready->count / 2) {
        uint32_t child = parent * 2 + 1;
        if (child + 1 < ready->count && module_ready_before(ready, ready->items[child + 1], ready->items[child]))
            ++child;
        if (!module_ready_before(ready, ready->items[child], last)) break;
        ready->items[parent] = ready->items[child];
        parent = child;
    }
    ready->items[parent] = last;
    return first;
}
static XrXirStatus module_order_edge_count(const XrXirDeclarations *d,
    XrCompileRequestControl *control, size_t *output) {
    size_t count = 0;
    uint32_t rows = 0;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        XrXirStatus status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        const XrXirSourceModule *module = &d->modules[m];
        if ((module->name_length && !module->name) || module->dependency_count > d->module_count ||
            (module->dependency_count && !module->dependencies)) return XR_XIR_BAD_STRUCTURE;
        if (module->dependency_count > SIZE_MAX - count) return XR_XIR_BUDGET;
        count += module->dependency_count;
    }
    *output = count;
    return XR_XIR_OK;
}
static XrXirStatus module_order_index(const XrXirDeclarations *d, ModuleOrderNode *nodes,
    ModuleOrderEdge *edges, ModuleReadyQueue *ready, XrCompileRequestControl *control) {
    size_t next_edge = 0;
    uint32_t rows = 0;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        XrXirStatus status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        const XrXirSourceModule *module = &d->modules[m];
        nodes[m].remaining = module->dependency_count;
        if (!module->dependency_count) module_ready_push(ready, m);
        for (uint32_t i = 0; i < module->dependency_count; ++i) {
            status = xir_receive_step(control, &rows);
            if (status != XR_XIR_OK) return status;
            uint32_t dep = module->dependencies[i];
            if (dep >= d->module_count) return XR_XIR_BAD_STRUCTURE;
            edges[next_edge] = (ModuleOrderEdge){nodes[dep].first_user, m};
            nodes[dep].first_user = ++next_edge;
        }
    }
    return XR_XIR_OK;
}
static XrXirStatus declaration_module_order(const XrXirCompileContext *context,
    const XrXirDeclarations *d, uint32_t *order, XrCompileRequestControl *control) {
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    size_t edge_count = 0;
    status = module_order_edge_count(d, control, &edge_count);
    if (status != XR_XIR_OK) return status;
    if (d->module_count == 1) {
        if (edge_count) return XR_XIR_BAD_STRUCTURE;
        if (order) order[0] = 0;
        return XR_XIR_OK;
    }
    ModuleOrderNode *nodes = xir_compile_calloc(context, d->module_count, sizeof(*nodes), &status);
    ModuleOrderEdge *edges = xir_compile_calloc(context, edge_count, sizeof(*edges), &status);
    ModuleReadyQueue ready = {d->modules, xir_compile_calloc(context, d->module_count, sizeof(*ready.items), &status), 0};
    uint32_t *result = order ? xir_compile_calloc(context, d->module_count, sizeof(*result), &status) : NULL;
    if (status == XR_XIR_OK) status = module_order_index(d, nodes, edges, &ready, control);
    uint32_t rows = 0;
    for (uint32_t step = 0; step < d->module_count && status == XR_XIR_OK; ++step) {
        if (!ready.count) { status = XR_XIR_BAD_STRUCTURE; break; }
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) break;
        uint32_t module = module_ready_pop(&ready);
        if (result) result[step] = module;
        for (size_t link = nodes[module].first_user; link; link = edges[link - 1].next) {
            status = xir_receive_step(control, &rows);
            if (status != XR_XIR_OK) break;
            uint32_t user = edges[link - 1].user;
            XR_DCHECK(nodes[user].remaining, "Each reverse edge retires once");
            if (!--nodes[user].remaining) module_ready_push(&ready, user);
        }
    }
    if (status == XR_XIR_OK) status = xir_receive_poll(control);
    if (status == XR_XIR_OK && result)
        memcpy(order, result, (size_t)d->module_count * sizeof(*result));
    xr_compile_resources_free(result);
    xr_compile_resources_free(ready.items);
    xr_compile_resources_free(edges);
    xr_compile_resources_free(nodes);
    return status;
}
XrXirStatus xr_xir_compile_declarations_order(const XrXirCompileContext *compile_context,
    const XrXirDeclarations *d, uint32_t *order) {
    if (!xir_compile_context_valid(compile_context) || !d || !order || !d->module_count || !d->modules)
        return XR_XIR_BAD_STRUCTURE;
    return declaration_module_order(compile_context, d, order, NULL);
}
static XrXirStatus declaration_module_shape(const XrXirDeclarations *d, uint32_t functions,
    XrCompileRequestControl *control) {
    uint32_t rows = 0;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        XrXirStatus status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        const XrXirSourceModule *module = &d->modules[m];
        if (!(module->name_length + (uint64_t) module->dependency_count * 4 <= SIZE_MAX))
            return XR_XIR_BUDGET;
        if (module->lexical_scope > d->module_count ||
            (module->lexical_scope && (module->lexical_scope == m + 1 ||
                d->modules[module->lexical_scope - 1].lexical_scope))) return XR_XIR_BAD_STRUCTURE;
        if (!module->name || !module->name_length || module->initializer >= functions ||
            (module->dependency_count && !module->dependencies) || module->dependency_count >= d->module_count ||
            memchr(module->name, 0, module->name_length) ||
            xr_utf8_core_scan_strict((const uint8_t *) module->name, module->name_length).error != XR_UTF8_OK)
            return XR_XIR_BAD_STRUCTURE;
        if (d->functions[module->initializer].module != m || d->functions[module->initializer].exported ||
            d->functions[module->initializer].test_role ||
            (d->functions[module->initializer].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_UNSAFE)) ||
            d->functions[module->initializer].nominal_owner || module->initializer == d->entry_function) return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus declaration_modules(const XrXirCompileContext *context,
    const XrXirDeclarations *d, uint32_t functions, XrCompileRequestControl *control) {
    XrXirStatus status = declaration_module_shape(d, functions, control);
    if (status != XR_XIR_OK || d->module_count == 1) return status;
    ModuleReadyQueue names = {d->modules, xir_compile_calloc(context, d->module_count, sizeof(*names.items), &status), 0};
    /* The one-based owner distinguishes this adjacency list without clearing
     * the target index for every module. */
    uint32_t *last_owner = xir_compile_calloc(context, d->module_count, sizeof(*last_owner), &status);
    uint32_t rows = 0;
    for (uint32_t m = 0; m < d->module_count && status == XR_XIR_OK; ++m) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) break;
        module_ready_push(&names, m);
        const XrXirSourceModule *module = &d->modules[m];
        for (uint32_t i = 0; i < module->dependency_count && status == XR_XIR_OK; ++i) {
            status = xir_receive_step(control, &rows);
            if (status != XR_XIR_OK) break;
            uint32_t target = module->dependencies[i];
            if (target >= d->module_count || target == m || last_owner[target] == m + 1) {
                status = XR_XIR_BAD_STRUCTURE;
                break;
            }
            last_owner[target] = m + 1;
        }
    }
    if (status == XR_XIR_OK) {
        uint32_t previous = module_ready_pop(&names);
        while (names.count && status == XR_XIR_OK) {
            status = xir_receive_step(control, &rows);
            if (status != XR_XIR_OK) break;
            uint32_t current = module_ready_pop(&names);
            if (module_name_compare(&d->modules[previous], &d->modules[current]) == 0)
                status = XR_XIR_BAD_STRUCTURE;
            previous = current;
        }
    }
    xr_compile_resources_free(last_owner);
    xr_compile_resources_free(names.items);
    return status;
}
#include "xxir_map_literal_declarations.inc.c"
#include "xxir_parameter_names.inc.c"
static XrXirStatus declarations_verify(const XrXirCompileContext *compile_context, const XrXirDeclarations *d, const XrXirTypes *types, const XrXirFunction *bodies, uint32_t functions, XrXirLinkageKind kind, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;
    if (kind != XR_XIR_PROGRAM && kind != XR_XIR_LIBRARY) return XR_XIR_BAD_STRUCTURE;
    if (!d) return kind == XR_XIR_PROGRAM ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    XirResultAccess search = {.control=control, .remaining=budget->limits.instructions};
    if (!budget) return XR_XIR_BAD_STRUCTURE;
    const XrXirCompileContext *work = budget;
    uint64_t fixed = sizeof(*d) + (uint64_t) d->module_count * sizeof(*d->modules) +
        (uint64_t) functions * sizeof(*d->functions) + (uint64_t) d->slot_count * sizeof(*d->slots) +
        (uint64_t) d->literal_count * sizeof(*d->literals) + (uint64_t)d->map_literal_count*sizeof(*d->map_literals) +
        (uint64_t)d->parameter_name_count*sizeof(*d->parameter_names) +
        (uint64_t)d->hashable_witness_count*sizeof(*d->hashable_witnesses);
    if ((fixed > SIZE_MAX) || (!(fixed <= SIZE_MAX)))
        return XR_XIR_BUDGET;
    if (!d->module_count || d->module_count > functions || !d->modules || !d->functions ||
        (kind == XR_XIR_PROGRAM ? (d->root_module >= d->module_count || d->entry_function >= functions) :
         (d->root_module != UINT32_MAX || d->entry_function != UINT32_MAX)) ||
        (d->slot_count && !d->slots) || (d->literal_count && !d->literals)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < functions; ++i)
        if (d->functions[i].module >= d->module_count || d->functions[i].exported > 1 ||
            d->functions[i].method_kind > XR_XIR_CONSTRUCTOR_FIELDS ||
            (d->functions[i].native_callable && !xr_native_callable_by_id(d->functions[i].native_callable)) ||
            d->functions[i].test_role > XR_XIR_TEST_ROLE_AFTER_EACH ||
            (d->functions[i].test_role != XR_XIR_TEST_ROLE_TEST && d->functions[i].test_timeout_milliseconds) ||
            d->functions[i].test_timeout_milliseconds > INT_MAX ||
            (d->functions[i].test_panic_code &&
             (d->functions[i].test_role != XR_XIR_TEST_ROLE_TEST ||
              d->functions[i].test_timeout_milliseconds || d->functions[i].test_panic_code > 9999)) ||
            (d->functions[i].test_role && (d->functions[i].nominal_owner || d->functions[i].cleanup_owner)) ||
            (!!d->functions[i].nominal_owner != (d->functions[i].method_kind != XR_XIR_NON_MEMBER)) ||
            (d->functions[i].promises & ~(XR_XIR_FUNCTION_NO_SUSPEND | XR_XIR_FUNCTION_GENERATOR |
                XR_XIR_FUNCTION_REST | XR_XIR_FUNCTION_OVERRIDE | XR_XIR_FUNCTION_DECLARED_NO_SUSPEND |
                XR_XIR_FUNCTION_UNSAFE | XR_XIR_FUNCTION_PACKAGE_C_FLAGS)) ||
            ((d->functions[i].promises & XR_XIR_FUNCTION_UNSAFE) &&
             (d->functions[i].cleanup_owner || d->functions[i].capture_owner || d->functions[i].native_callable ||
              d->functions[i].test_role ||
              (d->functions[i].method_kind != XR_XIR_NON_MEMBER &&
               d->functions[i].method_kind != XR_XIR_READ_METHOD &&
               d->functions[i].method_kind != XR_XIR_STATIC_METHOD))) ||
            ((d->functions[i].promises & XR_XIR_FUNCTION_PACKAGE_C_FLAGS) &&
             ((d->functions[i].promises & ~(XR_XIR_FUNCTION_PACKAGE_C_FLAGS | XR_XIR_FUNCTION_UNSAFE)) ||
              !(d->functions[i].promises & XR_XIR_FUNCTION_PACKAGE_C) ||
              ((d->functions[i].promises & XR_XIR_FUNCTION_PACKAGE_C_MAIN) &&
               (d->functions[i].promises & XR_XIR_FUNCTION_PACKAGE_C_PINNED)) ||
              kind != XR_XIR_PROGRAM || d->functions[i].module != d->root_module ||
              d->functions[i].native_callable || d->functions[i].method_kind ||
              d->functions[i].nominal_owner || d->functions[i].test_role ||
              d->functions[i].capture_owner || d->functions[i].cleanup_owner)) ||
            ((d->functions[i].promises & XR_XIR_FUNCTION_DECLARED_NO_SUSPEND) &&
             (!(d->functions[i].promises & XR_XIR_FUNCTION_NO_SUSPEND) || d->functions[i].cleanup_owner ||
              d->functions[i].native_callable ||
              (d->functions[i].method_kind != XR_XIR_NON_MEMBER &&
               d->functions[i].method_kind != XR_XIR_READ_METHOD &&
               d->functions[i].method_kind != XR_XIR_STATIC_METHOD))) ||
            ((d->functions[i].promises & XR_XIR_FUNCTION_REST) &&
             ((d->functions[i].method_kind != XR_XIR_NON_MEMBER && d->functions[i].method_kind != XR_XIR_MEMBER_HELPER) ||
              d->functions[i].cleanup_owner || d->functions[i].native_callable ||
              d->functions[i].test_role)) ||
            ((d->functions[i].promises & XR_XIR_FUNCTION_GENERATOR) &&
             (d->functions[i].cleanup_owner || d->functions[i].test_role ||
              (d->functions[i].promises & XR_XIR_FUNCTION_NO_SUSPEND)))) return XR_XIR_BAD_STRUCTURE;
    if (kind == XR_XIR_PROGRAM && (d->functions[d->entry_function].module != d->root_module ||
        d->functions[d->entry_function].nominal_owner || d->functions[d->entry_function].test_role ||
        (d->functions[d->entry_function].promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_UNSAFE))))
        return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = declaration_modules(work, d, functions, control);
    if(status==XR_XIR_OK)status=declaration_type_bindings_verify(compile_context,d,types,kind,control);
    if(status==XR_XIR_OK)status=declaration_map_literals_verify(compile_context,d);
    if(status==XR_XIR_OK)status=declaration_parameter_names_verify(compile_context,d,functions,types,true,control);
    if(status==XR_XIR_OK)status=xir_hashable_witnesses_shape(compile_context,types,d,functions,control);
    if (status != XR_XIR_OK) return status;
    for (uint32_t m=0;m<d->module_count;++m) {

        if (d->modules[m].storage>XR_XIR_MODULE_BIRTH_STORAGE ||
            (d->modules[m].storage==XR_XIR_MODULE_BIRTH_STORAGE &&
                (kind!=XR_XIR_PROGRAM || m==d->root_module))) return XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t i = 0; i < functions; ++i) {
        const XrXirFunctionIdentity *identity = &d->functions[i];
        if (identity->capture_count && !identity->capture_owner) return XR_XIR_BAD_STRUCTURE;
        if (identity->capture_owner) {
            if (identity->capture_owner > i || identity->exported || identity->native_callable ||
                identity->test_role || i == d->entry_function ||
                (identity->method_kind != XR_XIR_NON_MEMBER && identity->method_kind != XR_XIR_MEMBER_HELPER))
                return XR_XIR_BAD_STRUCTURE;
            const XrXirFunctionIdentity *parent = &d->functions[identity->capture_owner - 1];
            if (identity->module != parent->module || identity->nominal_owner != parent->nominal_owner ||
                (identity->cleanup_owner && identity->cleanup_owner != identity->capture_owner))
                return XR_XIR_BAD_STRUCTURE;
            for (uint32_t m = 0; m < d->module_count; ++m)
                if (d->modules[m].initializer == i) return XR_XIR_BAD_STRUCTURE;
        }
        if (identity->cleanup_owner) {
            if (identity->cleanup_owner > i || identity->exported || i == d->entry_function)
                return XR_XIR_BAD_STRUCTURE;
            const XrXirFunctionIdentity *parent = &d->functions[identity->cleanup_owner - 1];
            if (identity->module != parent->module || identity->nominal_owner != parent->nominal_owner ||
                identity->member_access != parent->member_access) return XR_XIR_BAD_STRUCTURE;
            for (uint32_t m = 0; m < d->module_count; ++m) {

                if (d->modules[m].initializer == i) return XR_XIR_BAD_STRUCTURE;
            }
        }
        uint32_t owner = d->functions[i].nominal_owner;
        uint32_t access = d->functions[i].member_access;
        if (access > XR_XIR_MEMBER_PROTECTED ||
            (access && (!owner || d->functions[i].exported))) return XR_XIR_BAD_STRUCTURE;
        if (!owner) continue;
        if (!types || !types->nominals || owner > types->nominals->count) return XR_XIR_BAD_STRUCTURE;
        const XrXirNominalTable *table = types->nominals;
        if (!table->declarations && !table->identities) return XR_XIR_BAD_STRUCTURE;
        XrXirLiteral name = table->declarations ? table->declarations[owner - 1].module :
            table->identities[owner - 1].module;
        const XrXirSourceModule *module = &d->modules[d->functions[i].module];

        if (!name.bytes || name.length != module->name_length || memcmp(name.bytes, module->name, name.length)) return XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t i = 0; i < d->slot_count; ++i) {
        const XrXirSlot *slot = &d->slots[i];
        if (slot->module >= d->module_count || slot->mutable > 1) return XR_XIR_BAD_STRUCTURE;
        bool cell = xr_xir_type_is_cell(types, slot->type);
        XrXirType logical = cell ? xr_xir_cell_element(types, slot->type) : slot->type;
        if (cell != !!slot->mutable || (logical != XR_XIR_UNIT && logical != XR_XIR_BOOL &&
            logical != XR_XIR_RUNE && !xr_xir_type_is_number(logical) &&
            !xr_xir_type_is_owned(types, logical))) return XR_XIR_BAD_TYPE;
        if (xr_xir_type_span(types, slot->type)) return XR_XIR_BAD_TYPE;
        XrXirModule scope = {XR_XIR_BUILT, bodies, functions, d, NULL, types, NULL, kind, NULL};
        XirTypeScratch scratch = {.resources=budget->resources};
        status = xir_type_result_access(budget, &scope, d->modules[slot->module].initializer,
            slot->type, &scratch, bodies ? &search : NULL);
        xir_type_scratch_free(&scratch);
        if (status != XR_XIR_OK) return status;
    }
    for (uint32_t i = 0; i < d->literal_count; ++i) {
        const XrXirLiteral *literal = &d->literals[i];

        if ((literal->length && !literal->bytes) ||
            xr_utf8_core_scan_strict((const uint8_t *) literal->bytes, literal->length).error != XR_UTF8_OK)
            return XR_XIR_BAD_STRUCTURE;
    }
    return declaration_module_order(work, d, NULL, control);
}
XrXirStatus xr_xir_compile_declarations_verify(const XrXirCompileContext *compile_context, const XrXirDeclarations *d, const XrXirTypes *types, uint32_t functions, XrXirLinkageKind kind, XrCompileRequestControl *control) {
    return declarations_verify(compile_context, d, types, NULL, functions, kind, control);
}
XR_FUNC XrXirStatus xir_module_declarations_verify(const XrXirCompileContext *context,
    const XrXirModule *module, XrCompileRequestControl *control) {
    if (!module || !module->functions || !module->function_count) return XR_XIR_BAD_STRUCTURE;
    return declarations_verify(context, module->declarations, module->types, module->functions,
        module->function_count, module->linkage_kind, control);
}
static XrXirStatus declaration_poll(XrCompileRequestControl *control) {
    return control ? xir_compile_resource_status(xr_compile_request_control_poll(control)) : XR_XIR_OK;
}
static void *declaration_copy(const XrXirCompileContext *compile_context, const void *input,
    size_t bytes, XrXirStatus *allocation_status, XrCompileRequestControl *control) {
    if (!control) return xir_compile_copy(compile_context,input,bytes,allocation_status);
    if (*allocation_status!=XR_XIR_OK || !bytes) return NULL;
    if (!input) { *allocation_status=XR_XIR_BAD_STRUCTURE;return NULL; }
    void *memory=xir_compile_alloc(compile_context,bytes,allocation_status);
    if (!memory) return NULL;
    *allocation_status=xir_compile_resource_status(xir_lower_copy_span(control,memory,input,bytes));
    if (*allocation_status!=XR_XIR_OK) { xr_compile_resources_free(memory);return NULL; }
    return memory;
}
void xr_xir_compile_declarations_free(XrXirDeclarations *d) {
    if (!d) return;
    declaration_map_literals_free(d);
    declaration_parameter_names_free(d);
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES;++f)
        xr_compile_resources_free((void *)d->type_bindings[f].rows);
    xr_compile_resources_free((void *)d->hashable_witnesses);
    xr_xir_compile_implementations_free((XrXirImplementationTable *)d->implementations);
    if (d->modules) for (uint32_t i = 0; i < d->module_count; ++i) {
        xr_compile_resources_free((void *) d->modules[i].name);
        xr_compile_resources_free((void *) d->modules[i].dependencies);
    }
    if (d->literals) for (uint32_t i = 0; i < d->literal_count; ++i) xr_compile_resources_free((void *) d->literals[i].bytes);
    xr_compile_resources_free((void *) d->modules); xr_compile_resources_free((void *) d->functions);
    xr_compile_resources_free((void *) d->slots); xr_compile_resources_free((void *) d->literals); xr_compile_resources_free(d);
}
XrXirStatus xr_xir_compile_declarations_clone(const XrXirCompileContext *compile_context, const XrXirDeclarations *source, uint32_t functions, XrCompileRequestControl *control, XrXirDeclarations **output) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus allocation_status = XR_XIR_OK;

    if (!output || *output) return XR_XIR_BAD_STRUCTURE;
    if (!source) { *output = NULL; return XR_XIR_OK; }
    allocation_status=declaration_map_literals_verify(compile_context,source);
    if(allocation_status!=XR_XIR_OK)return allocation_status;
    allocation_status=declaration_parameter_names_verify(compile_context,source,functions,NULL,false,control);
    if(allocation_status!=XR_XIR_OK)return allocation_status;

    allocation_status=declaration_poll(control);if (allocation_status!=XR_XIR_OK) return allocation_status;
    XrXirDeclarations *copy = xir_compile_calloc(compile_context, 1, sizeof(*copy), &allocation_status);
    if (!copy) return allocation_status;
    *copy = *source;
    copy->implementations = NULL;
    copy->modules=NULL;copy->functions=NULL;copy->slots=NULL;copy->literals=NULL;
    copy->map_literals=NULL;
    copy->parameter_names=NULL;
    copy->hashable_witnesses=NULL;
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES;++f) copy->type_bindings[f].rows=NULL;
    for (uint32_t f=0;f<XR_XIR_BIND_FAMILIES;++f) {
        const XrXirTypeBindings *table=&source->type_bindings[f];
        if (!!table->count!=!!table->rows) {allocation_status=XR_XIR_BAD_STRUCTURE;goto failed;}
        if (table->count>compile_context->limits.instructions ||
            (uint64_t)table->count*sizeof(*table->rows)>SIZE_MAX) {allocation_status=XR_XIR_BUDGET;goto failed;}
        if (!table->count) continue;
        copy->type_bindings[f].rows=declaration_copy(compile_context,table->rows,
            (size_t)table->count*sizeof(*table->rows),&allocation_status,control);
        if (allocation_status!=XR_XIR_OK) goto failed;
    }
    allocation_status=xir_hashable_witnesses_shape(compile_context,NULL,source,functions,control);
    if(allocation_status!=XR_XIR_OK)goto failed;
    copy->hashable_witnesses=declaration_copy(compile_context,source->hashable_witnesses,
        (size_t)source->hashable_witness_count*sizeof(*source->hashable_witnesses),&allocation_status,control);
    if(allocation_status!=XR_XIR_OK)goto failed;
    copy->modules = xir_compile_calloc(compile_context, source->module_count, sizeof(*source->modules), &allocation_status);
    copy->functions = declaration_copy(compile_context, source->functions, (size_t) functions * sizeof(*source->functions), &allocation_status,control);
    copy->slots = declaration_copy(compile_context, source->slots, (size_t) source->slot_count * sizeof(*source->slots), &allocation_status,control);
    copy->literals = source->literal_count ? xir_compile_calloc(compile_context, source->literal_count, sizeof(*source->literals), &allocation_status) : NULL;
    if (!copy->modules || !copy->functions || (source->slot_count && !copy->slots) ||
        (source->literal_count && !copy->literals)) goto failed;
    for (uint32_t i = 0; i < source->module_count; ++i) {
        allocation_status=declaration_poll(control);if (allocation_status!=XR_XIR_OK) goto failed;
        XrXirSourceModule *to = &((XrXirSourceModule *) copy->modules)[i];
        const XrXirSourceModule *from = &source->modules[i];
        *to = *from;to->name=NULL;to->dependencies=NULL;
        to->name = declaration_copy(compile_context, from->name, from->name_length, &allocation_status,control);
        to->dependencies = declaration_copy(compile_context, from->dependencies, (size_t) from->dependency_count * 4, &allocation_status,control);
        if (!to->name || (from->dependency_count && !to->dependencies)) goto failed;
    }
    for (uint32_t i = 0; i < source->literal_count; ++i) {
        allocation_status=declaration_poll(control);if (allocation_status!=XR_XIR_OK) goto failed;
        XrXirLiteral *to = &((XrXirLiteral *) copy->literals)[i];
        const XrXirLiteral *from = &source->literals[i];
        to->length = from->length;
        to->bytes = declaration_copy(compile_context, from->bytes, from->length, &allocation_status,control);
        if (from->length && !to->bytes) goto failed;
    }
    if(source->map_literal_count) {
        XrXirMapLiteral *literals=xir_compile_calloc(compile_context,source->map_literal_count,sizeof(*literals),&allocation_status);
        if(!literals)goto failed;
        copy->map_literals=literals;
        for(uint32_t n=0;n<source->map_literal_count;++n) {
            XrXirMapLiteral from=source->map_literals[n];
            literals[n].module=from.module;literals[n].count=from.count;literals[n].file.length=from.file.length;
            literals[n].file.bytes=declaration_copy(compile_context,from.file.bytes,from.file.length,&allocation_status,control);
            literals[n].items=declaration_copy(compile_context,from.items,(size_t)from.count*sizeof(*from.items),&allocation_status,control);
            if(allocation_status!=XR_XIR_OK)goto failed;
        }
    }
    if(source->parameter_name_count) {
        XrXirParameterNames *rows=xir_compile_calloc(compile_context,source->parameter_name_count,sizeof(*rows),&allocation_status);
        if(!rows)goto failed;
        copy->parameter_names=rows;
        for(uint32_t n=0;n<source->parameter_name_count;++n) {
            const XrXirParameterNames *from=&source->parameter_names[n];
            rows[n]=*from;rows[n].names=NULL;
            XrXirLiteral *names=from->count?xir_compile_calloc(compile_context,from->count,sizeof(*names),&allocation_status):NULL;
            if(from->count && !names)goto failed;
            rows[n].names=names;
            for(uint32_t p=0;p<from->count;++p) {
                names[p].length=from->names[p].length;
                names[p].bytes=declaration_copy(compile_context,from->names[p].bytes,from->names[p].length,&allocation_status,control);
                if(allocation_status!=XR_XIR_OK)goto failed;
            }
        }
    }
    allocation_status=declaration_poll(control);if (allocation_status!=XR_XIR_OK) goto failed;
    XrXirImplementationTable *implementations = NULL;
    XrXirStatus status = xr_xir_compile_implementations_copy_verified(compile_context, source->implementations, control, &implementations);
    if (status != XR_XIR_OK) { xr_xir_compile_declarations_free(copy); return status; }
    copy->implementations = implementations;
    allocation_status=declaration_poll(control);if (allocation_status!=XR_XIR_OK) goto failed;
    *output = copy;
    return XR_XIR_OK;
 failed:
    xr_xir_compile_declarations_free(copy);
    return allocation_status;
}

#include "xxir_class_method.inc.c"

#include "xxir_class_stage.inc.c"
