/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_view_lower_cases.h - Cold Checked view contracts and receiving owners
 */
#include "xir/xxir_checked.h"
#include "xir/xxir_effect_module_export_internal.h"
#include "lir/xlir_view.h"
#include "lir/xlir_slice_facts.h"
#include "lir/xlir_string.h"

/* After Checked retires, every term must describe a possible write.
 * A consuming twin may share its source's span. */
static void view_received_terms(const XrLirModule *module, const char *name) {
    XrLirSliceFacts *owner = NULL;
    XrLirSliceFactsView view = {0};
    OK(xr_lir_slice_facts_create(module, &owner));
    OK(xr_lir_slice_facts_view(owner, &view));
    size_t writes = 0, origins = 0, retained = 0;
    for (uint32_t f = 1; f <= view.function_count; ++f) {
        writes += view.functions[f].write.count;
        const XrLirSliceFunctionFact *row = &view.functions[f];
        if (row->function && row->result_parameter != UINT32_MAX) {
            ++origins;
            CHECK(row->available && row->result_parameter < row->parameter_count);
            if (!strcmp(name, "view_return")) CHECK(row->result_parameter == 0);
        }
    }
    for (size_t i = 0; i < view.term_count; ++i) {
        for (uint32_t f = 1; f <= view.function_count; ++f) {
            const XrLirSliceFunctionFact *row = &view.functions[f];
            if (i >= row->write.first && i - row->write.first < row->write.count) {
                ++retained;
                break;
            }
        }
    }
    if (!strcmp(name, "view_return")) CHECK(origins >= 2 && !view.term_count);
    if (!strcmp(name, "view_module_alias")) CHECK(writes);
    if (view.term_count != retained)
        fprintf(stderr, "%s: %zu of %zu loan terms used by the receiver\n", name, retained, view.term_count);
    CHECK(retained == view.term_count);
    xr_lir_slice_facts_destroy(owner);
}

static void view_cold_checked_sources(const char *programs) {
    char directory[2048];
    int written = snprintf(directory, sizeof(directory), "%s/../../fixtures/lir_cli/array_lower", programs);
    CHECK(written > 0 && (size_t)written < sizeof(directory));
    const char *names[] = {"view_return", "view_module_alias", "view_module_const", "view_phi", "view_conditional_cleanup",
        "view_copy_argument", "view_copy_unused_parameter", "string_append_values", "string_append_ref",
        "string_join", "string_append_loop", "string_parameter_loop", "panic_nullable_string_append", "readonly_byte_slice"};
    for (uint32_t n = 0; n < sizeof(names) / sizeof(*names); ++n) {
        char demo_directory[2048];
        written = snprintf(demo_directory, sizeof(demo_directory), "%s/../../../demos/07-advanced", programs);
        CHECK(written > 0 && (size_t)written < sizeof(demo_directory));
        bool original_u8 = !strcmp(names[n], "readonly_byte_slice");
        char *text = read_file(original_u8 ? demo_directory : directory, names[n], "xr");
        if (!strcmp(names[n],"string_append_ref")) {
            source_fixture_rejected(text,
                "E0382: the ref to the module variable `published` conflicts with the call of `actual`, which uses it");
            xr_free(text);
            continue;
        }
        SourceFixture fixture = source_fixture(text);
        xr_free(text);
        XrXirCheckedPacket packet = {0};
        CHECK(xr_xir_compile_checked_write(fixture.source.checked, &packet, NULL) == XR_XIR_OK);
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
        XrXirCompileContext receiver = {0};
        CHECK(xr_compile_resources_new(&limits, &receiver.resources) == XR_COMPILE_RESOURCE_OK);
        receiver.limits = xr_xir_compile_default_limits();
        XrXirArtifact *decoded = NULL, *closed = NULL;
        CHECK(xr_xir_compile_checked_read(&receiver, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
        xr_xir_compile_checked_packet_free(&packet);
        CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
        xr_xir_compile_artifact_free(decoded);
        XirModuleEffectExport *summary = NULL; XirModuleEffectExportView summary_view = {0};
        XirModuleEffectFunction first_summary = {0}; uint32_t summary_functions = 0;
        if (!strcmp(names[n],"view_return")) {
            const XrXirModule *actual=xr_xir_compile_artifact_module(closed);
            CHECK(xir_effects_module_export_copy(closed,&summary)==XR_XIR_OK && summary);
            CHECK(xir_effects_module_export_view(summary,&summary_view)==XR_XIR_OK && summary_view.module_access_complete &&
                summary_view.function_count==actual->function_count);
            summary_functions=summary_view.function_count; CHECK(summary_functions);
            memcpy(&first_summary,&summary_view.functions[0],sizeof(first_summary));
            for (uint32_t f=0;f<summary_functions;++f)
                CHECK(summary_view.functions[f].parameter_count==actual->functions[f].parameter_count &&
                    summary_view.functions[f].capture_count==actual->declarations->functions[f].capture_count);
        }
        XrLirLowered output = {0};
        XrLirLowerRequest request = {closed, fixture.source.snapshot, false, false};
        XrLirLowerFailure failure = {0};
        XrLirStatus status=xr_lir_lower_program_checked(&request,&output,&failure);
        if (status!=XR_LIR_OK)
            fprintf(stderr,"cold view case %s status%u f%u b%u i%u %u:%u: %s\n",names[n],(unsigned)status,
                failure.diagnostic.function,failure.diagnostic.block,failure.diagnostic.instruction,
                (unsigned)failure.diagnostic.source.line,(unsigned)failure.diagnostic.source.column,failure.diagnostic.message);
        OK(status); xr_lir_lower_failure_free(&failure);
        xr_xir_compile_artifact_free(closed);
        source_fixture_free(&fixture);
        xr_compile_resources_release(receiver.resources);
        if (summary) {
            CHECK(xir_effects_module_export_view(summary,&summary_view)==XR_XIR_OK &&
                summary_view.function_count==summary_functions && summary_view.module_access_complete);
            CHECK(!memcmp(&summary_view.functions[0],&first_summary,sizeof(first_summary)));
            xir_effects_module_export_free(summary);
        }
        OK(xr_lir_verify(output.module, NULL));
        if (!strcmp(names[n], "view_return") || !strcmp(names[n], "view_module_alias") ||
            !strcmp(names[n], "view_module_const")) view_received_terms(output.module, names[n]);
        if (!strcmp(names[n],"string_parameter_loop")) {
            CHECK(!xr_lir_intrinsic_count(output.module));
            xr_lir_lowered_free(&output);
            continue;
        }
        if (!strncmp(names[n],"string_",7) || !strcmp(names[n],"panic_nullable_string_append")) {
            uint32_t string_operation=0;
            OK(xr_lir_string_operation(output.module,XR_LIR_STRING_OP_BORROW_CELL,&string_operation));
            XrLirIntrinsic string_entry={0};
            OK(xr_lir_intrinsic_view(output.module,string_operation,&string_entry));
            CHECK(string_entry.operation == XR_LIR_STRING_OP_BORROW_CELL &&
                string_entry.result == XR_LIR_STRING_REF && string_entry.parameter_count == 1);
            xr_lir_lowered_free(&output);
            continue;
        }
        uint32_t intrinsic;
        XrLirStatus role = xr_lir_slice_operation(output.module, XR_LIR_SLICE_OP_NEW,
            original_u8 ? XR_LIR_U8 : XR_LIR_I64, XR_LIR_ARRAY_CELL, &intrinsic);
        if (!strcmp(names[n], "view_copy_unused_parameter")) {
            CHECK(role == XR_LIR_UNSUPPORTED);
        } else {
            OK(role);
            XrLirIntrinsic entry;
            OK(xr_lir_intrinsic_view(output.module, intrinsic, &entry));
            XrLirSliceIntrinsic shape;
            OK(xr_lir_slice_intrinsic_view(output.module, intrinsic, &shape));
            CHECK(shape.operation == XR_LIR_SLICE_OP_NEW && entry.parameter_count == 3 &&
                entry.parameters[0] == XR_LIR_ARRAY_CELL && entry.parameters[1] == XR_LIR_I64 && entry.parameters[2] == XR_LIR_I64);
            for (uint32_t f = 0; f < xr_lir_function_count(output.module); ++f) {
                XrLirFunction function = {0}; XrLirFunctionView view;
                OK(xr_lir_function_at(output.module, f, &function)); OK(xr_lir_function_view(output.module, function, &view));
                for (uint32_t b = 0; b < view.block_count; ++b) {
                    XrLirBlock block = {0}; XrLirBlockView body;
                    OK(xr_lir_block_at(output.module, function, b, &block)); OK(xr_lir_block_view(output.module, block, &body));
                    for (uint32_t i = 0; i < body.instruction_count; ++i) {
                        XrLirInstructionView instruction; OK(xr_lir_instruction_view(output.module, block, i, &instruction));
                        CHECK(instruction.type != XR_LIR_VIEW_CELL && instruction.type != XR_LIR_SLICE_I64);
                    }
                }
            }
        }
        xr_lir_lowered_free(&output);
    }
}
