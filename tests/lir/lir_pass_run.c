/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_pass_run.c - Source programs before and after the optimization passes
 *
 * KEY CONCEPT:
 *   lir_pass_run STDLIB FOLDER (MODE SOURCE)... handles many programs in one
 *   process. For program N it writes FOLDER/N.c and one line of facts about the
 *   LIR and the bytecode to FOLDER/facts.jsonl, and it runs the bytecode twice,
 *   whose output follows a line with the number.
 */
#include "base/xmalloc.h"
#include "vm/register/xrbc_code_owner.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_c.h"
#include "lir/xlir_inline.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_sccp.h"
#include "lir/xlir_types.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_source.h"
#include "xir/xxir_generic.h"
#include "vm/register/xrbc_lir.h"
#include "vm/register/xrbc_value_homes.h"
#include "../vm/rbc_support.h"
#include <inttypes.h>
#if defined(XR_OS_WINDOWS)
#include <fcntl.h>
#include <io.h>
#endif

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", program_path, __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XR_LIR_OK)

static const char *program_path = "";

typedef struct Facts {
    /* Functions that the entry reaches, and the calls in their reachable blocks. */
    uint64_t functions, calls, self_calls;
    uint32_t registers, spills, reference_spills;
    uint64_t owner_slots, payload_bytes, string_homes, string_slots;
} Facts;

static void add_count(uint64_t *total, uint64_t count) {
    CHECK(count <= UINT64_MAX - *total);
    *total += count;
}
static void count_string_homes(Facts *facts, const XrRbcModule *module, uint32_t function) {
    const XrLirValueHomes *homes = rbc_module_value_homes(module, function);
    if (!homes) return;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    CHECK(image && (!image->type_count || image->types) && (!image->owned_count || image->owned_offsets));
    CHECK((!homes->value_count || homes->values) &&
        (!homes->frame.slot_count || homes->frame.owned_offsets));
    add_count(&facts->owner_slots, homes->frame.slot_count);
    add_count(&facts->payload_bytes, homes->frame.payload_size);
    /* Values of one stationary owner chain share their slot, so String
     * owner slots count distinct slots, not values. */
    bool *used = homes->frame.slot_count ? xr_calloc(homes->frame.slot_count, sizeof(*used)) : NULL;
    CHECK(!homes->frame.slot_count || used);
    for (uint32_t n = 0; n < homes->value_count; ++n) {
        const XrLirValueHome *home = &homes->values[n + 1];
        if (!home->type) { CHECK(!home->owner_count); continue; }
        CHECK(home->type <= image->type_count);
        /* String formals borrow the caller's normalized home and borrowed
         * literals the execution's String. Their declared leaves do not
         * reserve any physical slots in this activation. */
        if (home->parameter || home->literal_borrow || !home->owner_count) continue;
        const XrtValueImageType *type = &image->types[home->type - 1];
        if (type->kind != XRT_VALUE_STRING) continue;
        CHECK(!home->parameter && home->owner_count == 1 && type->owned_count == 1 &&
            type->first_owned < image->owned_count && !image->owned_offsets[type->first_owned]);
        CHECK(home->size == sizeof(XrtManagedHeader *) && home->offset <= homes->frame.payload_size &&
            home->size <= homes->frame.payload_size - home->offset &&
            home->first_owner < homes->frame.slot_count &&
            homes->frame.owned_offsets[home->first_owner] == home->offset);
        add_count(&facts->string_homes, 1);
        if (!used[home->first_owner]) add_count(&facts->string_slots, home->owner_count);
        used[home->first_owner] = true;
    }
    xr_free(used);
}

static void *array(size_t count, size_t width) {
    CHECK(width && count <= SIZE_MAX / width);
    void *p = xr_calloc(count, width);
    CHECK(p || !count);
    return p;
}
static uint32_t function_ordinal(const XrLirModule *m, XrLirFunction wanted) {
    CHECK(wanted.module == m);
    for (uint32_t i = 0; i < xr_lir_function_count(m); ++i) {
        XrLirFunction f;
        OK(xr_lir_function_at(m, i, &f));
        if (f.id == wanted.id) return i;
    }
    CHECK(false);
    return 0;
}
static uint32_t block_ordinal(const XrLirModule *m, XrLirFunction f, uint32_t id) {
    XrLirFunctionView v;
    OK(xr_lir_function_view(m, f, &v));
    for (uint32_t b = 0; b < v.block_count; ++b) {
        XrLirBlock block;
        OK(xr_lir_block_at(m, f, b, &block));
        if (block.id == id) return b;
    }
    CHECK(false);
    return 0;
}

static void same_signature_registry(const XrLirModule *a, const XrLirModule *b) {
    CHECK(a != b && xr_lir_function_count(a) == xr_lir_function_count(b));
    for (uint32_t i = 0; i < xr_lir_function_count(a); ++i) {
        XrLirFunction af, bf;
        XrLirFunctionView av, bv;
        OK(xr_lir_function_at(a, i, &af)); OK(xr_lir_function_at(b, i, &bf));
        OK(xr_lir_function_view(a, af, &av)); OK(xr_lir_function_view(b, bf, &bv));
        CHECK(av.kind == bv.kind && av.extern_kind == bv.extern_kind && av.result == bv.result);
        CHECK(av.parameter_count == bv.parameter_count && av.name_length == bv.name_length);
        CHECK(!memcmp(av.name, bv.name, av.name_length));
        for (uint32_t p = 0; p < av.parameter_count; ++p)
            CHECK(av.parameter_types[p] == bv.parameter_types[p]);
    }
    CHECK(xr_lir_intrinsic_count(a) == xr_lir_intrinsic_count(b));
    for (uint32_t i = 0; i < xr_lir_intrinsic_count(a); ++i) {
        XrLirIntrinsic av, bv;
        OK(xr_lir_intrinsic_at(a, i, &av)); OK(xr_lir_intrinsic_at(b, i, &bv));
        CHECK(av.id == bv.id && av.parameter_count == bv.parameter_count &&
            av.result == bv.result && av.scalar_sync == bv.scalar_sync);
        for (uint32_t p = 0; p < av.parameter_count; ++p) CHECK(av.parameters[p] == bv.parameters[p]);
    }
}


static bool visit(uint8_t *seen, uint32_t *queue, uint32_t *count, uint32_t ordinal) {
    if (seen[ordinal]) return false;
    seen[ordinal] = 1;
    queue[(*count)++] = ordinal;
    return true;
}
static void count_block_calls(const XrLirModule *m, XrLirFunction f, XrLirBlock block, Facts *facts,
                              uint8_t *seen, uint32_t *queue, uint32_t *count) {
    XrLirBlockView view;
    OK(xr_lir_block_view(m, block, &view));
    for (uint32_t i = 0; i < view.instruction_count; ++i) {
        XrLirInstructionView op;
        OK(xr_lir_instruction_view(m, block, i, &op));
        if (op.op != XR_LIR_CALL) continue;
        XrLirFunction callee = {m, op.callee};
        XrLirFunctionView target;
        OK(xr_lir_function_view(m, callee, &target));
        if (target.kind == XR_LIR_FUNCTION_EXTERNAL) continue;
        ++facts->calls;
        if (op.callee == f.id) ++facts->self_calls;
        (void)visit(seen, queue, count, function_ordinal(m, callee));
    }
}
static void count_calls(const XrLirLowered *program, Facts *facts) {
    const XrLirModule *m = program->module;
    uint8_t *seen = array(xr_lir_function_count(m), 1);
    uint32_t *queue = array(xr_lir_function_count(m), sizeof(*queue)), count = 0;
    facts->calls = facts->self_calls = 0;
    (void)visit(seen, queue, &count, function_ordinal(m, program->entry));
    for (uint32_t at = 0; at < count; ++at) {
        XrLirFunction f;
        XrLirFunctionView v;
        OK(xr_lir_function_at(m, queue[at], &f));
        OK(xr_lir_function_view(m, f, &v));
        uint8_t *reached = array(v.block_count, 1);
        uint32_t *blocks = array(v.block_count, sizeof(*blocks)), block_count = 0;
        (void)visit(reached, blocks, &block_count, block_ordinal(m, f, v.entry));
        for (uint32_t b = 0; b < block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            XrLirInstructionView last;
            OK(xr_lir_block_at(m, f, blocks[b], &block));
            count_block_calls(m, f, block, facts, seen, queue, &count);
            OK(xr_lir_block_view(m, block, &view));
            CHECK(view.instruction_count);
            OK(xr_lir_instruction_view(m, block, view.instruction_count - 1, &last));
            for (uint32_t edge = 0; edge < last.edge_count; ++edge)
                (void)visit(reached, blocks, &block_count, block_ordinal(m, f, last.edges[edge].target));
        }
        xr_free(blocks);
        xr_free(reached);
    }
    facts->functions = count;
    xr_free(queue);
    xr_free(seen);
}

static void transform(XrLirLowered *current, bool inlining) {
    uint32_t ordinal = function_ordinal(current->module, current->entry);
    XrLirModule *next = NULL;
    OK(inlining ? xr_lir_inline(current->module, &next) : xr_lir_sccp(current->module, &next));
    same_signature_registry(current->module, next);
    XrLirFunction entry;
    OK(xr_lir_function_at(next, ordinal, &entry));
    xr_lir_lowered_free(current);
    *current = (XrLirLowered){next, entry};
}

static void check_initialization(const XrXirArtifact *closed, const XrLirLowered *lowered) {
    const XrXirModule *input = xr_xir_compile_artifact_module(closed);
    const XrXirDeclarations *d = input->declarations;
    uint32_t *order = array(d->module_count, sizeof(*order)), count = 0;
    uint8_t *active = array(d->module_count, 1);
    CHECK(xr_xir_compile_declarations_active(xr_xir_compile_artifact_context(closed),
        d, order, active, &count) == XR_XIR_OK);
    XrLirBlock block;
    XrLirBlockView view;
    OK(xr_lir_block_at(lowered->module, lowered->entry, 0, &block));
    OK(xr_lir_block_view(lowered->module, block, &view));
    XrLirFunctionView root;
    OK(xr_lir_function_view(lowered->module, lowered->entry, &root));
    bool stateful = root.parameter_count == 1;
    CHECK(view.instruction_count == count * (stateful ? 3u : 1u) + 2);
    for (uint32_t i=0; i<=count; ++i) {
        uint32_t selected = i == count ? d->entry_function : d->modules[order[i]].initializer;
        XrLirInstructionView call;
        XrLirFunctionView callee;
        uint32_t point = stateful ? i * 3 + (i < count ? 1u : 0u) : i;
        if (stateful && i < count) {
            XrLirInstructionView begin, ready;
            OK(xr_lir_instruction_view(lowered->module, block, point - 1, &begin));
            OK(xr_lir_instruction_view(lowered->module, block, point + 1, &ready));
            CHECK(begin.op == XR_LIR_MODULE_BEGIN && ready.op == XR_LIR_MODULE_READY);
            CHECK(begin.bits == order[i] && ready.bits == order[i]);
        }
        OK(xr_lir_instruction_view(lowered->module, block, point, &call));
        CHECK(call.op == XR_LIR_CALL);
        OK(xr_lir_function_view(lowered->module,
            (XrLirFunction){lowered->module, call.callee}, &callee));
        char prefix[32];
        int length = snprintf(prefix, sizeof(prefix), "f%u_", selected);
        CHECK(length > 0 && (size_t)length < sizeof(prefix) &&
            callee.name_length == (size_t)length + input->functions[selected].name_length &&
            !memcmp(callee.name, prefix, (size_t)length) &&
            !memcmp(callee.name + length, input->functions[selected].name,
                    input->functions[selected].name_length));
    }
    xr_free(active); xr_free(order);
}


static XrLirLowered source_lower(const char *path, const char *stdlib, XrCompileResources *resources) {
    XrCompilerSession *session = NULL;
    XrModuleIdentityAuthority authority = {0};
    char *authority_root = NULL;
    XrXirSourceResult source = {0};
    XrXirArtifact *closed = NULL;
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirSourceFailure failure = {0};
    CHECK(xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK);
    CHECK(xr_compile_module_identity_script_authority_from_source(resources, path,
        &authority, &authority_root) == XR_MODULE_OK);
    XrXirCompileContext context = {.resources = resources, .limits = xr_xir_compile_default_limits()};
    XrXirSourceRequest request = {.session = session, .entry_path = path, .authority = &authority,
        .context = &context, .linkage_kind = XR_XIR_PROGRAM, .stdlib_path = stdlib, .target = XR_XIR_HOST_TARGET};
    XrXirStatus status = xr_xir_compile_source_check(&request, &source, &diagnostic, &failure);
    if (status != XR_XIR_OK) fprintf(stderr, "source: %s\n", diagnostic.message);
    CHECK(status == XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(source.checked, &closed, NULL, NULL) == XR_XIR_OK);
    XrLirLowered lowered = {0};
    XrLirLowerFailure lower_failure = {0};
    XrLirLowerRequest lower = {closed, source.snapshot, false, false};
    XrLirStatus done = xr_lir_lower_program_with_archive(&lower, (XrLirLibraryEntry){0}, &lowered, &lower_failure);
    if (done != XR_LIR_OK) fprintf(stderr, "lower: %s\n", lower_failure.diagnostic.message);
    CHECK(done == XR_LIR_OK);
    check_initialization(closed, &lowered);
    xr_lir_lower_failure_free(&lower_failure);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_failure_free(&failure);
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
    xr_compile_resources_free(authority_root);
    return lowered;
}

static void count_storage(const XrRbcProgram *program, Facts *facts) {
    const XrRbcModule *module = xr_rbc_program_view(program);
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *body = &module->functions[f];
        if (facts->registers < body->register_count) facts->registers = body->register_count;
        facts->spills += body->spill_count;
        facts->reference_spills += body->reference_spill_count;
        count_string_homes(facts, module, (uint32_t)f);
    }
}

static void run_vm(XrRbcProgram *program) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK && execution);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && !xr_rbc_execution_run(execution));
    xr_rbc_execution_free(&execution);
    uint64_t bits = 1;
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK && xr_rbc_outcome_bits(outcome, &bits) && !bits);
    xr_rbc_outcome_free(&outcome);
}

static void run_program(int number, const char *folder, const char *mode, const char *stdlib, FILE *facts_file) {
    bool both = !strcmp(mode, "both"), inlining = both || !strcmp(mode, "inline"), constants = both || !strcmp(mode, "sccp");
    CHECK(inlining || constants || !strcmp(mode, "raw"));
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrLirLowered lowered = source_lower(program_path, stdlib, resources);
    if (constants) transform(&lowered, false);
    if (inlining) transform(&lowered, true);
    if (both) {
        /* The second round takes what the first one produced. */
        transform(&lowered, true);
        transform(&lowered, false);
    }
    Facts facts = {0};
    count_calls(&lowered, &facts);
    XrLirCRequest request = {lowered.module, lowered.entry, resources, program_path, NULL};
    XrLirCOutput output = {0};
    CHECK(xr_lir_emit_c(&request, &output, NULL) == XR_LIR_C_OK && output.entry_result == XR_LIR_I64);
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus compiled = xr_rbc_compile(lowered.module, lowered.entry, &program, &diagnostic);
    if (compiled != XR_RBC_COMPILE_OK)
        fprintf(stderr, "bytecode f%u b%u i%u: %s\n", diagnostic.function, diagnostic.block, diagnostic.instruction,
            diagnostic.message);
    CHECK(compiled == XR_RBC_COMPILE_OK && program);
    count_storage(program, &facts);
    /* Neither the C nor the bytecode needs the LIR from here on. */
    xr_lir_lowered_free(&lowered);
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%d.c", folder, number);
    CHECK(length > 0 && (size_t)length < sizeof(path));
    FILE *file = fopen(path, "wb");
    CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length && fclose(file) == 0);
    CHECK(fprintf(facts_file, "{\"functions\":%" PRIu64 ",\"calls\":%" PRIu64 ",\"self_calls\":%" PRIu64
        ",\"registers\":%u,\"spills\":%u,\"reference_spills\":%u,\"owner_slots\":%" PRIu64
        ",\"payload_bytes\":%" PRIu64 ",\"string_homes\":%" PRIu64 ",\"string_slots\":%" PRIu64 "}\n",
        facts.functions, facts.calls, facts.self_calls, facts.registers, facts.spills, facts.reference_spills,
        facts.owner_slots, facts.payload_bytes, facts.string_homes, facts.string_slots) > 0);
    CHECK(printf("\x1e%d\n", number) > 0 && fflush(stdout) == 0);
    run_vm(program);
    run_vm(program);
    CHECK(fflush(stdout) == 0);
    xr_rbc_program_destroy(program);
    xr_lir_c_output_free(&output);
    xr_compile_resources_release(resources);
}

int main(int argc, char **argv) {
    CHECK(argc > 4 && argc % 2 == 1);
#if defined(XR_OS_WINDOWS)
    CHECK(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/facts.jsonl", argv[2]);
    CHECK(length > 0 && (size_t)length < sizeof(path));
    FILE *facts = fopen(path, "wb");
    CHECK(facts);
    for (int i = 3; i < argc; i += 2) {
        program_path = argv[i + 1];
        run_program((i - 3) / 2, argv[2], argv[i], argv[1], facts);
    }
    CHECK(fclose(facts) == 0);
    return 0;
}
