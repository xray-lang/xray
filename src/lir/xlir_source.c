/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_source.c - One owned source-to-LIR compilation boundary
 *
 * KEY CONCEPT:
 *   The complete root is lowered before either backend can consume it.
 *   Failure transfers diagnostic owners without allocating during cleanup.
 */
#include "xlir_source.h"
#include "base/xchecks.h"
#include "xlir_builder.h"
#include "xlir_inline.h"
#include "xlir_internal.h"
#include "xlir_sccp.h"
#include "xlir_test_plan_internal.h"
#include "shared/xr_string_core.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_builtin_stdlib.h"
#include "types/xty_declarations.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_source_query_internal.h"
#include "xir/xxir_specialization_bindings.h"
#include <string.h>

static XrLirStatus source_optimize(XrLirLowered *lowered) {
    XrLirModule *optimized = NULL;
    XrLirStatus status = xr_lir_sccp(lowered->module, &optimized);
    if (status != XR_LIR_OK) return status;
    xr_lir_module_destroy(lowered->module);
    lowered->module = optimized;
    lowered->entry.module = optimized;
    optimized = NULL;
    status = xr_lir_inline(lowered->module, &optimized);
    if (status != XR_LIR_OK) return status;
    xr_lir_module_destroy(lowered->module);
    lowered->module = optimized;
    lowered->entry.module = optimized;
    return XR_LIR_OK;
}

static uint32_t source_find_test(const XrXirArtifact *checked, const char *name) {
    const XrXirModule *module = xr_xir_compile_artifact_module(checked);
    if (!module || !module->declarations || !module->declarations->functions)
        return UINT32_MAX;
    const XrXirDeclarations *declarations = module->declarations;
    size_t name_length = strlen(name);
    uint32_t selected = UINT32_MAX;
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrXirFunctionIdentity *identity = &declarations->functions[i];
        const XrXirFunction *function = &module->functions[i];
        if (identity->module != declarations->root_module ||
            identity->test_role != XR_XIR_TEST_ROLE_TEST ||
            function->name_length != name_length || memcmp(function->name, name, name_length))
            continue;
        if (selected != UINT32_MAX) return UINT32_MAX;
        selected = i;
    }
    return selected;
}

typedef struct SourceTestSelection {
    uint32_t source_function;
    uint32_t closed_function;
} SourceTestSelection;

static XrXirStatus source_map_function(const XrXirSpecializationMapView *map, uint32_t source,
    uint32_t *output) {
    if (source >= map->function_count || (!map->identity && !map->functions))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t closed = map->identity ? source : map->functions[source];
    uint32_t origin;
    if (closed == UINT32_MAX ||
        xr_xir_compile_specialization_origin(map->closed, closed, &origin) != XR_XIR_OK ||
        origin != source)
        return XR_XIR_BAD_STRUCTURE;
    *output = closed;
    return XR_XIR_OK;
}

static XrXirStatus source_receive_test(void *context, const XrXirSpecializationMapView *map) {
    SourceTestSelection *selection = context;
    return source_map_function(map, selection->source_function, &selection->closed_function);
}

static bool source_root_role(const XrXirDeclarations *declarations, uint32_t function) {
    const XrXirFunctionIdentity *identity = &declarations->functions[function];
    return identity->module == declarations->root_module &&
        identity->test_role != XR_XIR_TEST_ROLE_NONE;
}

static XrLirTestPlan *source_test_plan(const XrXirArtifact *checked, XrCompileResources *resources,
    const XrFingerprint *source_sha256) {
    const XrXirModule *module = xr_xir_compile_artifact_module(checked);
    if (!module || !module->declarations || !module->declarations->functions) return NULL;
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t count = 0;
    size_t size = sizeof(XrLirTestPlan);
    size_t row_size = sizeof(XrLirTestBinding) + (source_sha256 ? sizeof(XrLirTestCatalogEntry) : 0);
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (!source_root_role(declarations, f)) continue;
        size_t length = module->functions[f].name_length;
        if (SIZE_MAX - size < row_size || SIZE_MAX - size - row_size <= length) return NULL;
        size += row_size + length + 1;
        ++count;
    }
    XrLirTestPlan *plan = NULL;
    if (xr_compile_resources_alloc(resources, size, (void **)&plan) != XR_COMPILE_RESOURCE_OK)
        return NULL;
    *plan = (XrLirTestPlan){.role_count = count, .roles = (void *)(plan + 1)};
    char *name = (char *)(plan->roles + count);
    if (source_sha256) {
        plan->catalog = (void *)name;
        plan->source_sha256 = *source_sha256;
        name = (char *)(plan->catalog + count);
    }
    uint32_t row = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (!source_root_role(declarations, f)) continue;
        const XrXirFunction *function = &module->functions[f];
        size_t length = function->name_length;
        memcpy(name, function->name, length);
        name[length] = 0;
        const XrXirFunctionIdentity *identity = &declarations->functions[f];
        plan->roles[row] = (XrLirTestBinding){.role = (XrXirTestRole)identity->test_role, .function = f,
            .name = name, .name_length = length, .timeout_milliseconds = identity->test_timeout_milliseconds,
            .panic_code = identity->test_panic_code};
        if (plan->catalog) plan->catalog[row] = (XrLirTestCatalogEntry){.closed_function = UINT32_MAX,
            .timeout_milliseconds = plan->roles[row].timeout_milliseconds,
            .panic_code = plan->roles[row].panic_code};
        ++row;
        name += length + 1;
    }
    return plan;
}

static XrXirStatus source_receive_test_plan(void *context, const XrXirSpecializationMapView *map) {
    XrLirTestPlan *plan = context;
    const XrXirModule *closed = xr_xir_compile_artifact_module(map->closed);
    if (!closed || !closed->declarations || !closed->declarations->functions)
        return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < plan->role_count; ++i) {
        XrLirTestBinding *role = &plan->roles[i];
        if (role->function == UINT32_MAX) continue;
        XrXirStatus status = source_map_function(map, role->function, &role->function);
        if (status != XR_XIR_OK) return status;
        if (role->function >= closed->function_count) return XR_XIR_BAD_STRUCTURE;
        const XrXirFunctionIdentity *identity = &closed->declarations->functions[role->function];
        const XrXirFunction *function = &closed->functions[role->function];
        if (identity->module != closed->declarations->root_module ||
            (XrXirTestRole)identity->test_role != role->role ||
            identity->test_timeout_milliseconds != role->timeout_milliseconds ||
            identity->test_panic_code != role->panic_code ||
            function->name_length != role->name_length ||
            memcmp(function->name, role->name, role->name_length)) return XR_XIR_BAD_STRUCTURE;
        XrXirFunctionEffects control;
        role->synchronous = role->role != XR_XIR_TEST_ROLE_SKIP &&
            xr_xir_compile_specialization_control(map->closed, role->function, &control, NULL) == XR_XIR_OK &&
            control.suspend == XR_XIR_EFFECT_NONE;
        if (plan->catalog) plan->catalog[i].closed_function = role->function;
    }
    return XR_XIR_OK;
}

/* Select before assigning deadlines so every timed action belongs to the
 * same set of roots that will be compiled for this process. */
static uint32_t source_select_roles(XrLirTestPlan *plan, const XrXirArtifact *checked,
    XrLirTestSelection selection) {
    size_t length = selection.substring ? strlen(selection.substring) : 0;
    uint32_t target = selection.panic_name ? source_find_test(checked, selection.panic_name) : UINT32_MAX;
    uint32_t tests = 0, active = 0;
    for (uint32_t i = 0; i < plan->role_count; ++i) {
        XrLirTestBinding *row = &plan->roles[i];
        bool exclude = row->role == XR_XIR_TEST_ROLE_SKIP;
        if (row->role == XR_XIR_TEST_ROLE_TEST)
            exclude = selection.panic_name ? row->function != target || !row->panic_code :
                length && !xr_string_core_contains(row->name, row->name_length, selection.substring, length);
        if (exclude) {
            row->function = UINT32_MAX;
        } else {
            ++active;
            if (row->role == XR_XIR_TEST_ROLE_TEST) ++tests;
        }
    }
    if (tests) return active;
    for (uint32_t i = 0; i < plan->role_count; ++i)
        plan->roles[i].function = UINT32_MAX;
    return 0;
}

static XrLirStatus source_lower_selected(const XrLirLowerRequest *request, XrLirTestPlan *plan,
    XrLirTestBinding *active, uint32_t count, XrLirLowered *lowered, XrLirLowerFailure *failure) {
    uint32_t next = 0;
    for (uint32_t i = 0; i < plan->role_count; ++i)
        if (plan->roles[i].function != UINT32_MAX) active[next++] = plan->roles[i];
    XrLirStatus status = xr_lir_lower_test_plan_checked(request, active, count, lowered, failure);
    if (status != XR_LIR_OK) return status;
    next = 0;
    for (uint32_t i = 0; i < plan->role_count; ++i)
        if (plan->roles[i].function != UINT32_MAX) plan->roles[i].function = active[next++].function;
    return XR_LIR_OK;
}

/* The binding ABI alone loses argument labels and the checked effect contract.
 * Compare the declaration before specialization changes its function ordinal. */
static bool source_math_interface_matches(const XrXirArtifact *checked, uint32_t index,
    const XrXirBuiltinFunction *exported) {
    const XrXirDeclarations *declarations = xr_xir_compile_artifact_module(checked)->declarations;
    if (declarations->functions[index].promises != exported->promises) return false;
    const XrXirParameterNames *labels = xr_xir_parameter_names_find(declarations,
        XR_XIR_PARAMETER_FUNCTION, index, 0);
    if (!labels || labels->parameter_offset || labels->count != exported->parameter_count || !labels->names)
        return false;
    for (uint32_t p = 0; p < labels->count; ++p) {
        const XrXirLiteral label = exported->parameters[p].name;
        if (!label.bytes || !label.length || label.length != labels->names[p].length ||
            !labels->names[p].bytes ||
            !xr_lir_internal_name_bytes_equal(label.bytes, labels->names[p].bytes, label.length)) return false;
    }
    const XrXirEffectFacts facts = xr_xir_checked_effects_read(checked, index);
    return facts.status == XR_XIR_OK && facts.control.suspend == exported->control.suspend &&
        facts.control.suspend_conditional == exported->control.suspend_conditional &&
        facts.control.throws == exported->control.throws && facts.root.requires_root == exported->root.requires_root &&
        facts.root.unresolved == exported->root.unresolved && facts.root.requires_pinned == exported->root.requires_pinned;
}

/* Find the function that the archive supplies as compiled code; NULL when the
 * source must be compiled. The archive's fingerprint covers the source of one
 * module. Use the Checked declaration owner before consulting that snapshot's
 * bytes. Name or signature alone cannot identify the archive's code. */
static const char *source_library_entry(const XrXirSourceResult *source, const XrXirArtifact *closed,
    const XrXirBuiltinStdlibModule *archive, uint32_t *selected) {
    const XrXirTarget *target = xr_xir_compile_artifact_target(source->checked);
    if (!archive || !target || !xr_xir_target_equal(&archive->producer_target, target) ||
        !archive->bindings || !archive->functions || !archive->canonical.bytes || !archive->canonical.length) return NULL;
    const XrXirBuiltinFunction *exported = NULL;
    const char *symbol = NULL;
    for (uint32_t i = 0; i < archive->binding_count; ++i) {
        const XrXirBuiltinScalarBinding *binding = &archive->bindings[i];
        if (binding->abi != XR_XIR_BUILTIN_F64_TERNARY || !binding->entry.ternary ||
            binding->function_row >= archive->function_count)
            continue;
        if (exported) return NULL;
        exported = &archive->functions[binding->function_row];
        if (!xr_xir_builtin_math_export_matches(binding, exported->name)) return NULL;
        symbol = binding->symbol;
    }
    if (!exported || exported->parameter_count != 3 || !exported->parameters || exported->result.array ||
        exported->result.scalar != XR_XIR_F64 || exported->error != XR_XIR_NEVER) return NULL;
    for (uint32_t i = 0; i < exported->parameter_count; ++i) {
        const XrXirBuiltinParameter *parameter = &exported->parameters[i];
        if (parameter->type.array || parameter->type.scalar != XR_XIR_F64 ||
            parameter->mode != XR_PARAM_READ) return NULL;
    }

    const XrXirModule *checked = xr_xir_compile_artifact_module(source->checked);
    const XrXirDeclarations *declarations = checked->declarations;
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(source->snapshot);
    if (!declarations || !view) return NULL;
    const XrXirSourceQueryModule *module = NULL;
    for (uint32_t i = 0; i < view->module_count; ++i) {
        const XrXirSourceQueryModule *candidate = &view->modules[i];
        if (!candidate->identity || strlen(candidate->identity) != archive->canonical.length ||
            memcmp(candidate->identity, archive->canonical.bytes, archive->canonical.length))
            continue;
        if (module) return NULL;
        module = candidate;
    }
    if (!module || memcmp(module->fingerprint.bytes, archive->source_fingerprint.bytes,
                          sizeof(module->fingerprint.bytes))) return NULL;

    uint32_t ordinal = UINT32_MAX;
    for (uint32_t i = 0; i < checked->function_count; ++i) {
        const XrXirFunction *function = &checked->functions[i];
        const XrXirFunctionIdentity *identity = &declarations->functions[i];
        if (!identity->exported || identity->module >= declarations->module_count ||
            identity->method_kind != XR_XIR_NON_MEMBER || identity->native_callable ||
            identity->capture_owner ||
            function->name_length != exported->name.length ||
            memcmp(function->name, exported->name.bytes, function->name_length)) continue;
        const XrXirSourceModule *owner = &declarations->modules[identity->module];
        if (owner->name_length != archive->canonical.length ||
            memcmp(owner->name, archive->canonical.bytes, archive->canonical.length)) continue;
        if (ordinal != UINT32_MAX ||
            !xr_xir_builtin_dependencies_compiled(declarations, identity->module, view) ||
            function->parameter_count != 3 || function->result != XR_XIR_F64 ||
            function->error_type != XR_XIR_NEVER || function->consume_parameter_count ||
            function->escaping_parameter_count ||
            (checked->generics && checked->generics[i].parameter_count)) return NULL;
        for (uint32_t p = 0; p < function->parameter_count; ++p)
            if (function->parameters[p] != XR_XIR_F64) return NULL;
        ordinal = i;
    }
    if (ordinal == UINT32_MAX || !source_math_interface_matches(source->checked, ordinal, exported)) return NULL;
    const XrXirModule *specialized = xr_xir_compile_artifact_module(closed);
    bool found = false;
    for (uint32_t i = 0; i < specialized->function_count; ++i) {
        uint32_t origin;
        if (xr_xir_compile_specialization_origin(closed, i, &origin) == XR_XIR_OK &&
            origin == ordinal) {
            if (found) return NULL;
            found = true;
            *selected = i;
        }
    }
    return found ? symbol : NULL;
}

static void source_suspend_report(const XrXirArtifact *closed, XrLirSuspendReport *output) {
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    XrLirSuspendReport report = {.collected = true};
    for (uint32_t i = 0; i < module->function_count; ++i) {
        XrXirFunctionEffects control;
        if (xr_xir_compile_specialization_control(closed, i, &control, NULL) != XR_XIR_OK)
            ++report.unavailable;
        else if (control.suspend == XR_XIR_EFFECT_NONE)
            ++report.synchronous;
        else if (control.suspend == XR_XIR_EFFECT_MAY)
            ++report.may_suspend;
        else
            ++report.unresolved;
    }
    *output = report;
}

/* Query helpers can return unsupported while selecting an implementation.
 * Only the final lowering verdict rejects an accepted source program.
 * The entry identifies the program, while the original diagnostic may
 * point into an imported module. Read the borrowed function name before
 * retiring the specialized artifact. The compiler call site needs only
 * its file name and line, independent of the build machine's directories. */
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
static void source_report_refusal(const char *entry, const XrXirArtifact *closed,
    const XrLirLowerFailure *failure) {
    const XrLirDiagnostic *d = &failure->diagnostic;
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    const XrXirFunction *fn = module && module->functions && d->function &&
        d->function <= module->function_count ? &module->functions[d->function - 1] : NULL;
    bool named = fn && fn->name && fn->name_length;
    const char *name = named ? fn->name : "<module>";
    const int length = named ? (int)(fn->name_length < 192 ? fn->name_length : 192) : 8;
    const char *base = failure->site_file ? failure->site_file : "<unknown>";
    for (const char *p = base; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    fprintf(stderr, "compiler defect: Checked program rejected by LIR\nprogram: %s\n%s:%u:%u: %s\n"
        "function: %.*s (%u), block: %u, instruction: %u\nsite: %s:%u\n",
        entry, failure->owned_path ? failure->owned_path : entry,
        d->source.line, d->source.column, d->message, length, name,
        d->function, d->block, d->instruction, base, failure->site_line);
    fflush(stderr);
    XR_CHECK(false, "lowering must implement every accepted program");
}
#endif

static XrLirSourceStatus source_compile(const XrLirSourceRequest *request, const char *test_name,
    const XrXirBuiltinStdlibModule *archive, const struct XrNativePackagePlan *package,
    XrLirLowered *output, XrLirTestPlan **plan_output, const XrLirTestSelection *filter,
    bool catalog, XrLirSuspendReport *report, XrLirSourceFailure *failure) {
    if (!request || !request->resources || !request->entry_path || !request->entry_path[0] ||
        (plan_output ? *plan_output != NULL :
            !output || output->module || output->entry.module || output->entry.id) || !failure ||
        failure->stage != XR_LIR_SOURCE_OK || failure->lower.owned_path ||
        !xr_xir_compile_source_failure_empty(&failure->source_failure))
        return XR_LIR_SOURCE_BAD_ARGUMENT;

    if (report) *report = (XrLirSuspendReport){0};
    XrCompilerSession *session = NULL;
    XrModuleIdentityAuthority authority = {0};
    char *root = NULL;
    XrXirSourceResult source = {0};
    XrXirArtifact *closed = NULL;
    XrLirLowered lowered = {0};
    XrLirTestPlan *plan = NULL;
    XrLirTestBinding *active = NULL;
    uint32_t active_count = 0;
    XrLirSourceStatus status = XR_LIR_SOURCE_PREPARATION_FAILED;
    if (xr_compile_session_new(request->resources, &session) != XR_COMPILE_RESOURCE_OK)
        goto cleanup;
    if (!request->authority &&
        xr_compile_module_identity_script_authority_from_source(request->resources,
            request->entry_path, &authority, &root) != XR_MODULE_OK)
        goto cleanup;

    XrXirCompileContext context = {request->resources, xr_xir_compile_default_limits()};
    XrXirSourceRequest input = {.session = session, .entry_path = request->entry_path,
        .authority = request->authority ? request->authority : &authority,
        .context = &context, .stdlib_path = request->stdlib_path, .lockfile = request->lockfile,
        .linkage_kind = XR_XIR_PROGRAM, .target = request->target};
    status = XR_LIR_SOURCE_CHECK_FAILED;
    XrFingerprint source_sha256;
    XrXirStatus checked = catalog
        ? xr_xir_compile_source_check_entry_sha256(&input, &source, &failure->source,
            &failure->source_failure, &source_sha256)
        : xr_xir_compile_source_project_file(&input, package, &source, &failure->source,
            &failure->source_failure);
    if (checked != XR_XIR_OK)
        goto cleanup;

    SourceTestSelection test = {UINT32_MAX, UINT32_MAX};
    if (test_name) {
        status = XR_LIR_SOURCE_TEST_SELECTION_FAILED;
        test.source_function = source_find_test(source.checked, test_name);
        if (test.source_function == UINT32_MAX) goto cleanup;
    }
    if (plan_output) {
        status = XR_LIR_SOURCE_PREPARATION_FAILED;
        plan = source_test_plan(source.checked, request->resources, catalog ? &source_sha256 : NULL);
        if (!plan) goto cleanup;
        if (filter) {
            active_count = source_select_roles(plan, source.checked, *filter);
            if (!active_count) {
                status = filter->panic_name ? XR_LIR_SOURCE_TEST_SELECTION_FAILED : XR_LIR_SOURCE_OK;
                goto cleanup;
            }
            if (xr_compile_resources_calloc(request->resources, active_count, sizeof(*active),
                    (void **)&active) != XR_COMPILE_RESOURCE_OK) goto cleanup;
        }
        if (catalog || filter) {
            for (uint32_t i = 0; i < plan->role_count; ++i) {
                XrLirTestBinding *role = &plan->roles[i];
                role->automatic_deadline = role->function != UINT32_MAX &&
                    role->role == XR_XIR_TEST_ROLE_TEST && role->timeout_milliseconds != 0;
            }
        }
    }
    status = XR_LIR_SOURCE_SPECIALIZATION_FAILED;
    XrXirDiagnostic specialization = {0};
    if (test_name) {
        XrXirSpecializationReceiver receiver = {&test, source_receive_test};
        failure->specialization_status = xr_xir_compile_specialize_receive(source.checked, &receiver,
            &closed, &specialization, NULL);
    } else if (plan) {
        XrXirSpecializationReceiver receiver = {plan, source_receive_test_plan};
        failure->specialization_status = xr_xir_compile_specialize_receive(source.checked, &receiver,
            &closed, &specialization, NULL);
    } else {
        failure->specialization_status = xr_xir_compile_specialize(source.checked, &closed,
            &specialization, NULL);
    }
    if (failure->specialization_status != XR_XIR_OK) goto cleanup;
    if (report) source_suspend_report(closed, report);

    status = XR_LIR_SOURCE_LOWER_FAILED;
    XrLirLowerRequest lower_request = {closed, source.snapshot, request->overflow_checks, request->inline_calls};
    XrLirStatus lower_status;
    if (active)
        lower_status = source_lower_selected(&lower_request, plan, active, active_count, &lowered, &failure->lower);
    else if (plan)
        lower_status = xr_lir_lower_test_plan_checked(&lower_request, plan->roles, plan->role_count,
            &lowered, &failure->lower);
    else if (test_name)
        lower_status = xr_lir_lower_test_checked(&lower_request, test.closed_function, &lowered, &failure->lower);
    else
    {
        XrLirLibraryEntry entry = {0};
        /* The archive was compiled without checks. */
        entry.symbol = source_library_entry(&source, closed, request->overflow_checks ? NULL : archive, &entry.function);
        lower_status = xr_lir_lower_program_with_archive(&lower_request, entry, &lowered, &failure->lower);
    }
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (lower_status != XR_LIR_OK && lower_status != XR_LIR_OUT_OF_MEMORY)
        source_report_refusal(request->entry_path, closed, &failure->lower);
#endif
    if (lower_status != XR_LIR_OK) goto cleanup;

    status = XR_LIR_SOURCE_OK;

cleanup:
    xr_compile_resources_free(active);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
    xr_compile_resources_free(root);
    if (status == XR_LIR_SOURCE_OK && lowered.module && request->optimize &&
        source_optimize(&lowered) != XR_LIR_OK)
        status = XR_LIR_SOURCE_OPTIMIZATION_FAILED;
    if (status == XR_LIR_SOURCE_OK) {
        if (plan) {
            plan->lowered = lowered;
            *plan_output = plan;
        } else {
            *output = lowered;
        }
    } else {
        xr_lir_lowered_free(&lowered);
        xr_lir_test_plan_free(plan);
        failure->stage = status;
    }
    return status;
}

XR_FUNC XrLirSourceStatus xr_lir_compile_source(const XrLirSourceRequest *request,
    XrLirLowered *output, XrLirSourceFailure *failure) {
    return xr_lir_compile_source_with_archive(request, NULL, output, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_source_with_archive(const XrLirSourceRequest *request,
    const XrXirBuiltinStdlibModule *archive, XrLirLowered *output, XrLirSourceFailure *failure) {
    return source_compile(request, NULL, archive, NULL, output, NULL, NULL, false, NULL, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_source_with_report(const XrLirSourceRequest *request,
    const XrXirBuiltinStdlibModule *archive, XrLirSuspendReport *report,
    XrLirLowered *output, XrLirSourceFailure *failure) {
    return xr_lir_compile_project_source(request, archive, NULL, report, output, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_project_source(const XrLirSourceRequest *request,
    const XrXirBuiltinStdlibModule *archive, const struct XrNativePackagePlan *package,
    XrLirSuspendReport *report, XrLirLowered *output, XrLirSourceFailure *failure) {
    return source_compile(request, NULL, archive, package, output, NULL, NULL, false, report, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_test_source(const XrLirSourceRequest *request,
    const char *test_name, XrLirLowered *output, XrLirSourceFailure *failure) {
    if (!test_name || !test_name[0]) return XR_LIR_SOURCE_BAD_ARGUMENT;
    return source_compile(request, test_name, NULL, NULL, output, NULL, NULL, false, NULL, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_test_plan(const XrLirSourceRequest *request,
    XrLirTestPlan **output, XrLirSourceFailure *failure) {
    if (!output) return XR_LIR_SOURCE_BAD_ARGUMENT;
    return source_compile(request, NULL, NULL, NULL, NULL, output, NULL, false, NULL, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_test_plan_selected(const XrLirSourceRequest *request,
    XrLirTestSelection selection, XrLirTestPlan **output, XrLirSourceFailure *failure) {
    if (!output || (selection.panic_name && (selection.substring || !*selection.panic_name)))
        return XR_LIR_SOURCE_BAD_ARGUMENT;
    return source_compile(request, NULL, NULL, NULL, NULL, output, &selection, false, NULL, failure);
}

XR_FUNC XrLirSourceStatus xr_lir_compile_test_catalog(const XrLirSourceRequest *request,
    XrLirTestPlan **output, XrLirSourceFailure *failure) {
    if (!output) return XR_LIR_SOURCE_BAD_ARGUMENT;
    return source_compile(request, NULL, NULL, NULL, NULL, output, NULL, true, NULL, failure);
}

XR_FUNC void xr_lir_test_plan_free(XrLirTestPlan *plan) {
    if (!plan) return;
    xr_lir_lowered_free(&plan->lowered);
    xr_compile_resources_free(plan);
}

XR_FUNC void xr_lir_source_failure_free(XrLirSourceFailure *failure) {
    if (!failure) return;
    xr_xir_compile_source_failure_free(&failure->source_failure);
    xr_lir_lower_failure_free(&failure->lower);
    memset(failure, 0, sizeof(*failure));
}
