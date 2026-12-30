/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_module.inc.c - Emit the C translation unit and its root adapters
 *
 * KEY CONCEPT:
 *   The admitted closure supplies declarations, bodies and metadata.
 *   Root adapters enter those bodies through the selected runtime ABI.
 */

/* The root of a program that asked for the main thread is the main domain.
 * Any other may continue on any worker once it first waits. */
static void c_root_domain(LirC *c, XrLirFunction root) {
    if (c->tasks) c_format(c, "    xrt_native_task_root_%s();\n",
        c->request->module->functions[root.id - 1].main_only ? "main" : "unpin");
}
static void c_standalone_root(LirC *c, XrLirType result) {
    if (c_managed_leaf(c, result)) { c_values_root(c); return; }
    const char *type = c_type(c, result);
    XR_DCHECK(type != NULL && c->runtime, "a bound root keeps its admitted result type");
    c->function = c->request->entry;
    c->block = c->instruction = 0;
    c->source = (XrLirSource) {0};
    if (c->state) {
        c_state_root(c, result);
        return;
    }
    c_text(c, "static void xrl_invoke(void *context) {\n");
    c_root_domain(c, c->request->entry);
    const bool step = c_task_step(c, c->request->entry.id);
    if (result == XR_LIR_UNIT)
        c_text(c, "    (void)context;\n    ");
    else if (step)
        c_text(c, "    const int64_t xrl_word = ");
    else
        c_format(c, "    %s xrl_result = ", type);
    if (step) {
        c_text(c, "xrt_native_task_drive_step("); c_fresh_step_call(c, c->request->entry.id);
        c_text(c, "), 0).value;\n");
        if (result != XR_LIR_UNIT) {
            c_format(c, "    const %s xrl_result = ", type);
            c_from_word(c, result, "xrl_word");
            c_text(c, ";\n");
        }
    } else {
        c_function_name(c, c->request->entry.id);
        c_text(c, "();\n");
    }
    if (result != XR_LIR_UNIT)
        c_format(c, "    if (xrt_exec_current()->status == XRT_STATUS_OK) *(%s *)context = xrl_result;\n", type);
    c_text(c, "}\n\n");
    c_format(c, "%s xray_lir_entry(void) {\n", type);
    const char *runner = "xrt_run_standalone";
    if (result == XR_LIR_UNIT) {
        c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, NULL, %s, %s);\n", runner, c_execution_flags(c), c_task_runtime(c));
    } else {
        c_format(c, "    %s result;\n", type);
        c_format(c, "    %s(&xrt_standalone_source_map, xrl_invoke, &result, %s, %s);\n", runner, c_execution_flags(c), c_task_runtime(c));
        c_text(c, "    return result;\n");
    }
    c_text(c, "}\n\n");
}

static void c_hosted_entry(LirC *c, XrLirType result) {
    bool has_result = result != XR_LIR_UNIT;
    bool managed_result = c_managed_leaf(c, result);
    const char *type = managed_result ? "XrtManagedHeader *" : c_type(c, result);
    c_text(c, "\ntypedef struct XrlHostedEntry {\n"
        "    XrtHostLoop loop;\n"
        "    XrtSynchronousRoot run_host;\n"
        "    void *context;\n");
    if (has_result) c_format(c, "    %s result;\n", type);
    c_text(c, "} XrlHostedEntry;\n\n");
    c_text(c, c->state ? "static void xrl_hosted_invoke(void *context, XrtModuleState *state) {\n" :
        "static void xrl_hosted_invoke(void *context) {\n");
    c_text(c, "    XrlHostedEntry *host = context;\n");
    c_format(c, "    xrl_invoke(%s%s);\n", has_result ? "&host->result" : "NULL", c->state ? ", state" : "");
    c_text(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) return;\n"
        "    if (xrt_main_install(&host->loop) != XRT_STATUS_OK) return;\n"
        "    host->run_host(host->context);\n"
        "    (void)xrt_main_uninstall();\n"
        "}\n\n");
    c_format(c, "%s xray_lir_entry_hosted(const XrtHostLoop *loop, XrtSynchronousRoot run_host, void *context) {\n", type);
    c_text(c, "    if (!loop || !loop->post || !loop->quit || !run_host) abort();\n"
        "    XrlHostedEntry host = {.loop=*loop, .run_host=run_host, .context=context};\n");
    const char *runner = c->state ?
        "xrt_run_standalone_state" : "xrt_run_standalone";
    c_format(c, "    %s(&xrt_standalone_source_map, xrl_hosted_invoke, &host%s, %s, xrt_task_runtime());\n",
        runner, c->state ? ", &xrl_state_spec" : "", c_execution_flags(c));
    if (has_result) c_text(c, "    return host.result;\n");
    c_text(c, "}\n");
}
/* Compiler target macros belong to the emitted target, not this host.
 * The selected binary64 closure must fail before unsupported C can execute. */
static void c_preamble(LirC *c) {
    if (c->runtime) c_text(c, "#include <stdlib.h>\n");
    if (c->f64 || c->f32) {
        c_text(c, "#if defined(_M_FP_FAST) || defined(__FAST_MATH__) || "
            "(defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)\n"
            "#error F64_TRANSPORT_REQUIRES_NONFAST_FLOATING_POINT_MODE\n#endif\n"
            "#include <stdint.h>\n#include <stddef.h>\n#include <limits.h>\n#include <float.h>\n#include <string.h>\n"
            "#include <stdio.h>\n"
            "#if CHAR_BIT != 8 || FLT_RADIX != 2 || DBL_MANT_DIG != 53 || "
            "DBL_MIN_EXP != -1021 || DBL_MAX_EXP != 1024\n"
            "#error F64_TRANSPORT_REQUIRES_BINARY64\n#endif\n"
            "_Static_assert(CHAR_BIT == 8 && sizeof(double) == 8 && sizeof(uint64_t) == 8, "
            "\"binary64 object size\");\n"
            "_Static_assert(FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MIN_EXP == -1021 "
            "&& DBL_MAX_EXP == 1024, \"binary64 precision\");\n\n");
        if (c->f32)
            c_text(c, "_Static_assert(sizeof(float) == 4 && FLT_MANT_DIG == 24 && FLT_MIN_EXP == -125 "
                "&& FLT_MAX_EXP == 128, \"binary32 precision\");\n"
                "_Static_assert(FLT_EVAL_METHOD == 0, \"binary32 evaluation\");\n\n");
        if (c->f32_narrow) {
            c_text(c, "static float xrl_narrow_f32(double value) {\n"
                "    uint64_t raw;\n"
                "    memcpy(&raw, &value, sizeof(raw));\n"
                "    uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);\n");
            c_format(c, "    if (magnitude <= UINT64_C(0x%" PRIx64 ")) return (float)value;\n",
                XR_LIR_F32_MAX_F64_BITS);
            c_text(c, "    uint32_t sign = (uint32_t)(raw >> 32) & UINT32_C(0x80000000);\n"
                "    uint32_t bits = magnitude > UINT64_C(0x7ff0000000000000) ? UINT32_C(0x7fc00000) :\n");
            c_format(c, "        sign | (magnitude < UINT64_C(0x%" PRIx64 ") ? UINT32_C(0x7f7fffff) : UINT32_C(0x7f800000));\n",
                XR_LIR_F32_OVERFLOW_F64_BITS);
            c_text(c, "    float result;\n"
                "    memcpy(&result, &bits, sizeof(result));\n"
                "    return result;\n"
                "}\n\n");
        }
        if (c->f32_arithmetic)
            c_text(c, "static float xrl_canonical_f32(float value) {\n"
                "    uint32_t bits;\n"
                "    memcpy(&bits, &value, sizeof(bits));\n"
                "    if ((bits & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000)) {\n"
                "        bits = UINT32_C(0x7fc00000);\n"
                "        memcpy(&value, &bits, sizeof(value));\n"
                "    }\n"
                "    return value;\n"
                "}\n\n");
    } else {
        c_text(c, "#include <stdint.h>\n#include <stddef.h>\n#include <string.h>\n#include <stdio.h>\n\n");
    }
}
static bool c_value_layout_status(LirC *, XrLirValueLayoutStatus);
/* Error reporters get their metadata rewritten to this module's value image
 * type ids, in its own array; the literal's own bytes stay as LIR wrote them. */
static void c_error_metadata(LirC *c, uint32_t id, const uint8_t *bytes, size_t length) {
    size_t written = 0;
    void *memory = NULL;
    if (!c->value_layouts) {
        c_error(c, XR_LIR_C_INVALID_LIR, "error metadata has no value layout set"); return;
    }
    if (!c_value_layout_status(c, xr_lir_error_metadata_resolve(c->value_layouts, bytes, length, NULL, 0, &written)) ||
        !c_resource(c, xr_compile_resources_calloc(c->request->resources, written, 1, &memory))) return;
    if (c_value_layout_status(c, xr_lir_error_metadata_resolve(c->value_layouts, bytes, length, memory, written, &written))) {
        c_format(c, "static const unsigned char xrl_error_metadata%" PRIu32 "[] = {", id);
        for (size_t b = 0; b < written && c_request_poll(c); ++b)
            c_format(c, "%s0x%02x", b ? "," : "", (unsigned)((const uint8_t *)memory)[b]);
        c_text(c, "};\n");
    }
    xr_compile_resources_free(memory);
}
static void c_literals(LirC *c) {
    for (uint32_t i = 0; i < xr_lir_literal_count(c->request->module) && c_request_poll(c); ++i) {
        if (!c->used_literals[i]) continue;
        XrLirLiteral literal = {0};const uint8_t *bytes = NULL;size_t length = 0;
        xr_lir_literal_at(c->request->module, i, &literal);
        xr_lir_literal_view(c->request->module, literal, &bytes, &length);
        if (c->used_literals[i] & C_LITERAL_ERROR_METADATA) c_error_metadata(c, i + 1, bytes, length);
        if (!(c->used_literals[i] & C_LITERAL_BYTES)) continue;
        c_format(c, "_Static_assert((uint64_t)(size_t)UINT64_C(%" PRIu64 ") == UINT64_C(%" PRIu64
            "), \"literal length fits size_t\");\n", (uint64_t)length, (uint64_t)length);
        c_format(c, "static const unsigned char xrl_literal%" PRIu32 "[] = {", i + 1);
        for (size_t b = 0; b < length && c_request_poll(c); ++b) c_format(c, "0x%02x,", (unsigned)bytes[b]);
        c_text(c, "0};\n");
    }
    /* The execution keeps one String per literal; this set names them. */
    if (c->literal_set)
        c_format(c, "static const XrtLiteralSet xrl_literal_set = {UINT32_C(%" PRIu32 ")};\n",
            xr_lir_literal_count(c->request->module));
}
static void c_emit(LirC *c, XrLirType root_result) {
    XR_DCHECK(c->closure_count && c->closure[0] == c->request->entry.id,
              "emission starts from the explicit execution root");
    c_preamble(c);
    if (c->test_action_count)
        c_text(c, "#include \"runtime/native/xnative_test_session.h\"\n");
    if (c->json_host_result)
        c_text(c, "#include \"runtime/native/xnative_json_host.h\"\n");
    if (c->channels) c_text(c, "#include \"xray_native_channel.h\"\n");
    if (c->tasks || c->test_deadlines.count) c_text(c, "#include \"xray_native_task.h\"\n");
    if (c->direct_step_results) {
        c_text(c, "typedef struct { const struct XrtInlineValueHome *home; const struct XrtInlineValueSpec *spec; } XrlResultHome;\n"
            "typedef struct { int64_t value, second; struct XrtManagedHeader *owner; const XrlResultHome *landing; ");
        if (c->step_staged_results) c_text(c, "void *staged; void (*staged_drop)(void *); ");
        c_text(c, "bool present, ok, ready, discard; } XrlDirectStepResult;\n");
    }
    if (c->overflow_checks) c_text(c, "#include \"xray_native_overflow.h\"\n");
    if (c->iterators) c_text(c, "#include \"xray_native_iterator.h\"\n");
    if (c->callables) c_text(c,"#include \"xray_native_function.h\"\n");
    if (c->runtime || c->runtime_header)
        c_text(c, "#include \"xray_native_runtime.h\"\n\n");
    if (c->string_values || c->arrays || c->maps || c->inline_values || c->views || c->cells)
        c_text(c, "#include <string.h>\n#include \"xray_native_values.h\"\n#include \"xray_native_place.h\"\n\n");
    else if (c->atomics || c->tasks || c->task_timeouts || c->iterators || c->sum_projection)
        c_text(c, "#include \"xray_native_values.h\"\n");
    else if (c->value_types) c_text(c, "typedef struct XrtManagedHeader XrtManagedHeader;\n");
    if (c->value_types) c_text(c, "#include \"xray_native_value_image.h\"\n\n");
    if (c->state || c->i64_refs) c_text(c, "#include \"xray_native_state.h\"\n\n");
    if (c->i64_refs)
        c_text(c,"typedef XrtNativeI64Ref XrlI64Ref;\n");
    if (c->views) c_text(c, "#include \"xray_native_window.h\"\n\n");
    if (c->arrays) c_text(c, "#include \"xray_native_array.h\"\n");
    if (c->maps) c_text(c, "#include \"xray_native_map.h\"\n\n");
    if (c->displays) c_text(c, "#include \"xray_native_pod.h\"\n\n");
    /* Copies name the library function itself rather than a checked macro
     * form (C11 7.1.4), so the C compiler sees fixed-size copies as loads and
     * stores before it vectorizes a loop. Generated code bounds every copy. */
    c_text(c, "#undef memcpy\n\n");
    /* Three MSVC optimizer warnings describe correct generated code, however
     * strictly it is compiled. C4723: dividing a float by zero has an IEEE
     * result, and integer divisors are checked before the division. C4702:
     * once an inlined call makes a failure certain, the ordinary path after
     * it is unreachable. C4756: narrowing a constant folds the conversion that
     * the range check in front of it never reaches. The state at a function's
     * opening brace counts. */
    c_text(c, "#if defined(_MSC_VER) && !defined(__clang__)\n"
        "#pragma warning(disable : 4702 4723 4756)\n#endif\n\n");
    c_text(c, "_Static_assert((int32_t)UINT32_C(4294967295) == -1 && (int64_t)UINT64_C(18446744073709551615) == -1, "
        "\"a signed conversion keeps the bits\");\n"
        "_Static_assert(-INT64_C(5) >> 1 == -INT64_C(3), \"a signed shift fills with the sign\");\n\n");
    if (c->json_displays)
        c_text(c, "extern XrtManagedHeader *xrt_native_json_scalar_display_create("
            "const XrtValueImage *, uint32_t, const void *, uint32_t);\n\n");
    c_constructed_types(c);
    c_values_landing_types(c);
    if (c->step_callables || c->compact_steps) c_step_value_types(c);
    c_task_split_mark(c);
    if (c->step_callables || c->task_splits) c_step_body_macro(c);
    c_callable_types(c);
    /* Edge and return helpers name value-home types in this image. */
    if (c->state) c_state_layout(c);
    else if (c->value_image) {
        c->value_image_begin = c->length;
        c_value_image(c,xr_lir_value_image_view(c->value_image));
        c->value_image_end = c->length;
    }
    c->value_helper_at = c->length;
    c_values_helpers(c);
    c_locations(c);
    c_literals(c);
    c_map_literals(c);
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        c->function = (XrLirFunction) {c->request->module, c->closure[n]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        c_values_function(c);
        if (!c_request_poll(c))
            return;
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL) {
            if (c->view.extern_kind == XR_LIR_EXTERN_LIBRARY_F64_TERNARY)
                c_format(c, "extern double %s(double, double, double);\n", c->view.name);
            if (c->view.extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64)
                c_format(c, "extern int64_t xrp_call_%" PRIu32 "(int64_t);\n", c->function.id);
            continue;
        }
        c_signature(c, false);
        uint32_t roles = c->seen[c->function.id - 1];
        if (roles & LIR_C_TASK_WORKER) c_task_worker(c, false);
        if (roles & LIR_C_STEP_WORKER) c_task_worker(c, true);
        if ((roles & LIR_C_TASK_BODY) && !(roles & LIR_C_TASK_SPLIT) && c_step_restores(c)) c_step_restore(c, "xrl_f");
    }
    c_callable_entries(c);
    c_source_map(c);
    for (uint32_t n = 0; n < c->closure_count && c->status == XR_LIR_C_OK; ++n) {
        c->function = (XrLirFunction) {c->request->module, c->closure[n]};
        xr_lir_function_view(c->request->module, c->function, &c->view);
        if (!c_request_poll(c))
            return;
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL)
            continue;
        c_prepare_divisors(c);
        c_values_function(c);
        xr_lir_loop_reads_free(&c->loop_reads);
        if (xr_lir_loop_reads(c->request->module, c->function, &c->loop_reads) != XR_LIR_OK) {
            c_error(c, XR_LIR_C_OUT_OF_MEMORY, "cannot analyse loop-invariant Map reads");
            return;
        }
        xr_lir_held_facts_free(&c->held_facts);
        if (xr_lir_held_facts(c->request->module, c->function, &c->held_facts) != XR_LIR_OK) {
            c_error(c, XR_LIR_C_OUT_OF_MEMORY, "cannot analyse held Array operations");
            return;
        }
        if (c_typed_pair_step(c,c->function.id)) {
            c_format(c,"static XrtTaskStep xrl_start_pair%u(void *context) { return ",c->function.id);
            c_fresh_step_call(c,c->function.id);
            c_format(c,", (const XrlStepArgs%u *)context); }\n",c->function.id);
        }
        c_task_frame(c);
        if (c->status != XR_LIR_C_OK || !c_deferred_literals(c) || (!c->task_live && !c_scalar_forms(c)) ||
            !c_owner_locals(c)) return;
        c_signature(c, true);
        for (uint32_t p = 0; p < c->view.parameter_count && c_request_poll(c); ++p) {
            XrLirType type = c->view.parameter_types[p];
            if (c_indirect_parameter(c, type))
                c_format(c, "    %s p%" PRIu32 " = *arg%" PRIu32 ";\n", c_type(c, type), p, p);
        }
        c->pending_return = false;
        c->frame_ready = false;
        c->leave_edge = 0;
        c->cold_length = 0;
        c->cold_count = 0;
        c_declarations(c);
        c_task_dispatch(c);
        c_format(c, "    goto bb%" PRIu32 ";\n", c->view.entry);
        uint32_t *layout = c_block_layout(c);
        if (!layout) return;
        /* The DFS stack and next-edge cursors are dead. The first row
         * becomes frame_at_exit and the second the plan of error landings. */
        const uint32_t *errors = c_error_landings(c, layout + 2 * (size_t)c->view.block_count);
        if (c->status != XR_LIR_C_OK) {
            xr_compile_resources_free(layout);
            return;
        }
        void *offsets = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)c->view.block_count + 1,
                sizeof(size_t), &offsets))) {
            xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
            return;
        }
        size_t *starts = offsets;
        /* Classify blocks once, before any block can be elided. Each
         * landing owns one mark per instruction and a final end mark. */
        void *landing_storage = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, c->view.block_count,
                sizeof(uint32_t), &landing_storage))) {
            xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
            xr_compile_resources_free(landing_storage);
            return;
        }
        uint32_t *landing_mark = landing_storage, mark_count = 0;
        for (uint32_t b = 0; b < c->view.block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            landing_mark[b] = UINT32_MAX;
            if ((errors && errors[b]) || c_ladder_block(c, block, &view)) {
                if (view.instruction_count >= UINT32_MAX - mark_count) {
                    xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
                    xr_compile_resources_free(landing_mark);
                    c_error(c, XR_LIR_C_OVERFLOW, "too many release ladder marks");
                    return;
                }
                landing_mark[b] = mark_count;
                mark_count += view.instruction_count + 1;
            }
        }
        void *mark_storage = NULL;
        if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, (size_t)mark_count + 1,
                sizeof(size_t), &mark_storage))) {
            xr_compile_resources_free(layout); xr_compile_resources_free(offsets);
            xr_compile_resources_free(mark_storage); xr_compile_resources_free(landing_storage);
            return;
        }
        size_t *marks = mark_storage;
        /* The layout stack and predecessor IDs remain available until
         * reordering. Read facts only from already emitted blocks. */
        uint32_t *frame_at_exit = layout + c->view.block_count;
        const uint32_t *predecessor = frame_at_exit + 2 * (size_t)c->view.block_count;
        for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            c->block = block.id;
            if (!c_request_poll(c)) {
                xr_compile_resources_free(layout); xr_compile_resources_free(starts);
                xr_compile_resources_free(marks); xr_compile_resources_free(landing_mark);
                return;
            }
            starts[b] = c->length;
            uint32_t pred = predecessor[b];
            /* A frame established by the entry block dominates every
             * subsequent block, including joins and loop headers. Only
             * synchronous paths can establish this fact. */
            uint32_t entry = c->view.entry;
            c->frame_ready = (entry && entry <= b && frame_at_exit[entry - 1]) ||
                (pred && pred <= b && frame_at_exit[pred - 1]);
            c->array_frame_block = 0;
            uint32_t error = errors ? errors[b] : 0;
            c_format(c, "bb%" PRIu32 ": ;\n", block.id);
            if (error) c_stage_error(c, error);
            uint32_t first = landing_mark[b];
            bool ladder = first != UINT32_MAX;
            c->release_ladder = ladder;
            c->string_clear_until = 0;
            for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                c->instruction = i + 1;
                c->source = v.source;
                if (ladder) marks[first + i] = c->length;
                if (error && i + 1 == view.instruction_count) {
                    /* The return still owns its source-map entry. */
                    if (c_string_point(c, &v) && c_located(&v.source)) ++c->location_cursor;
                    c_return_staged_error(c, error);
                } else c_instruction(c, &v);
            }
            if (ladder) marks[first + view.instruction_count] = c->length;
            frame_at_exit[b] = c->frame_ready;
        }
        starts[c->view.block_count] = c->length;
        if (c->status == XR_LIR_C_OK) c_block_reorder(c, layout, starts, marks, landing_mark, mark_count);
        xr_compile_resources_free(layout); xr_compile_resources_free(starts);
        xr_compile_resources_free(marks); xr_compile_resources_free(landing_mark);
        /* Every block ends in a jump, return or nonreturning call, so only
         * the jumps into the out-of-line paths reach them. */
        if (c->cold_length) c_bytes(c, c->cold, c->cold_length);
        if (c->pending_return) {
            c_text(c, "xrl_pending: ;\n");
            /* Each consumed C parameter owns its value until its adopt
             * empties it. The landing formal already belongs to the caller. */
            for (uint32_t k = 0; k < c->view.consumed_parameter_count && c_request_poll(c); ++k) {
                uint32_t p = c->view.consumed_parameters[k];
                if (c_landing_formal(c, p)) continue;
                if (c_managed_leaf(c, c->view.parameter_types[p])) {
                    c_format(c, "    if (p%" PRIu32 ") xrt_managed_home_clear(&p%" PRIu32 ");\n", p, p);
                    continue;
                }
                char formal[16];
                snprintf(formal, sizeof(formal), "&p%" PRIu32, p);
                c_value_drop_home(c, c->homes->values[c->view.parameters[p]].type, formal, 0);
            }
            if (c->seen[c->function.id - 1] & LIR_C_LOCAL_OWNER_SLOTS) c_local_owners(c, true);
            c_values_leave(c, 0);
            c_pending_return(c);
        }
        c_text(c, "}\n\n");
        xr_compile_resources_free(c->task_live); c->task_live = NULL;
        xr_compile_resources_free(c->task_spills); c->task_spills = NULL;
        xr_lir_loop_reads_free(&c->loop_reads);
        xr_lir_held_facts_free(&c->held_facts);
        xr_compile_resources_free(c->deferred_literals); c->deferred_literals = NULL;
        xr_compile_resources_free(c->held_slots); c->held_slots = NULL;
        xr_compile_resources_free(c->aliases); c->aliases = NULL;
        xr_compile_resources_free(c->fused); c->fused = NULL;
        xr_compile_resources_free(c->owner_local); c->owner_local = NULL;
    }
    if (c->status == XR_LIR_C_OK) {
        if (c->test_action_count) c_test_session_roots(c);
        else if (c->json_host_result) c_values_json_host_result(c);
        else if (c->runtime) c_standalone_root(c, root_result);
    }
    c_value_helpers_splice(c);
    c_value_image_prune(c);
    XR_DCHECK(c->status != XR_LIR_C_OK || c->location_cursor == c->location_count,
              "ordinary output calls consume their own static location IDs");
}
