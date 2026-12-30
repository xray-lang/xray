/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_callable.inc.c - Typed native entries over borrowed stack environments
 *
 * KEY CONCEPT:
 *   One entry union contains real compatible function pointers. The public
 *   callable carries that object's address, never a converted code pointer.
 *   Constructor scope checks protect every borrowed capture through the call.
 */
static bool c_callable_type(LirC *c, XrLirType type, XrLirCallableType *output) {
    XrLirCallableType view;
    if (xr_lir_callable_type_view(c->request->module, type, &view) != XR_LIR_OK) return false;
    if (output) *output = view;
    return true;
}
static bool c_net_conn_wrapper(const XrLirModule *module, XrLirType type) {
    XrLirType payload;
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    return xr_lir_class_payload(module, type, &payload) && !xr_lir_class_storage(module, type) &&
        !xr_lir_class_parent(module, type) && xr_lir_aggregate_fields(module, payload, &fields, &count) == XR_LIR_OK &&
        count == 1 && xr_lir_class_storage(module, fields[0].type) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
}
static bool c_step_typed_arguments(LirC *c, uint32_t count, const XrLirType *types) {
    for (uint32_t p = 0; p < count; ++p)
        if ((xr_lir_word_scalar(types[p]) && types[p] != XR_LIR_I64 && types[p] != XR_LIR_I1) ||
            types[p] == XR_LIR_ARRAY || types[p] == XR_LIR_ARRAY_REF ||
            types[p] == XR_LIR_STRING_REF || types[p] == XR_LIR_I64_REF ||
            xr_lir_collection_ref(c->request->module, types[p]) ||
            xr_lir_inline_ref_payload(c->request->module, types[p]) || xr_lir_hash_type(c->request->module, types[p]) ||
            c_net_conn_wrapper(c->request->module, types[p]) || c_callable_type(c, types[p], NULL)) return true;
    return false;
}
static bool c_step_struct_arguments(LirC *c, uint32_t function);
static bool c_tagged_arguments(const LirC *c, uint32_t id);
static const char *c_task_argument_kind(const LirC *c, XrLirType type);
static const char *c_task_argument_member(XrLirType type);
/* How a suspending function value returns to its caller. A scalar takes one
 * word beside the pending step, a counted reference the result slot of the
 * step, and any other value the storage that the caller provides. */
typedef enum LirCStepResult { LIR_C_STEP_WORD, LIR_C_STEP_OWNER, LIR_C_STEP_PLACED } LirCStepResult;
static LirCStepResult c_callable_step_result(const LirC *c, XrLirType type) {
    if (type == XR_LIR_UNIT || xr_lir_word_scalar(type)) return LIR_C_STEP_WORD;
    return c_step_owner_kind(c, type) ? LIR_C_STEP_OWNER : LIR_C_STEP_PLACED;
}
/* A word and a result slot have no room for an error, so the step of a
 * function value that can throw uses the storage for either outcome. */
static LirCStepResult c_callable_step_transfer(const LirC *c, bool throws, XrLirType type) {
    return throws ? LIR_C_STEP_PLACED : c_callable_step_result(c, type);
}
static LirCStepResult c_callable_step_signature(const LirC *c, const XrLirCallableType *signature) {
    return c_callable_step_transfer(c, signature->throws, signature->result);
}
static bool c_callable_can_step(const LirC *c, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && c->constructed_types[type - XR_LIR_TYPE_COUNT].step_callable;
}
static XrLirCallableForms c_step_receivers(const LirC *c, XrLirType target) {
    const XrLirModule *m = c->request->module;
    XrLirCallableForms forms = xr_lir_internal_callable_forms(m, target);
    uint32_t used = 0;
    for (uint32_t i = 0; i < forms.count; ++i) {
        XrLirType type = forms.types[i];
        if (type == target || xr_lir_callable_accepts(m, type, target)) forms.types[used++] = type;
    }
    forms.count = used;
    return forms;
}
static uint32_t c_callable_environment(LirC *, uint32_t);
/* The module state that the entry of a stored function hands to its body. */
static void c_callable_state_argument(LirC *c, uint32_t function) {
    const XrLirClosureTarget closure = c->request->module->functions[function - 1].closure;
    if (!closure.capture_count) c_text(c, "(XrtModuleState *)context");
    else if (c_callable_environment(c, function)) c_text(c, "xrt_native_worker_state()");
    else c_format(c, "env->c%" PRIu32, closure.capture_count);
}
/* A checked State-only constructor has no stack-backed capture. The
 * existing root State remains alive until its scheduler activations join. */
static bool c_callable_state_context(const LirC *c, const XrLirInstructionView *v) {
    XrLirClosureTarget target = c->request->module->functions[v->callee - 1].closure;
    return target.state_capture && !target.capture_count;
}
static bool c_i64_ref_point(LirC *c, const XrLirInstructionView *v) {
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) &&
        c_value_type(c, v->operands[0]) == XR_LIR_I64_REF;
}
static bool c_callable_point(LirC *c, const XrLirInstructionView *v) {
    return v->op == XR_LIR_FUNCTION_REF || v->op == XR_LIR_CALL_INDIRECT ||
        v->op == XR_LIR_INVOKE_INDIRECT || v->op == XR_LIR_PROTECTED_I64_CALL || v->op == XR_LIR_FUNCTION_WEAKEN ||
        (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_I64_CELL) ||
        ((v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) &&
         c_value_type(c, v->operands[0]) == XR_LIR_I64_CELL) || c_i64_ref_point(c,v);
}
static const char *c_callable_parameter_type(LirC *c, XrLirCallableParameter parameter) {
    if (parameter.mode != XR_PARAM_REF) return c_type(c, parameter.type);
    if (xr_lir_value_ref_payload(c->request->module, parameter.type)) return c_type(c, parameter.type);
    if (parameter.type == XR_LIR_I64_REF) return "XrlI64Ref";
    if (parameter.type == XR_LIR_ARRAY || parameter.type == XR_LIR_MAP_STRING_I64) return "XrtPlace";
    return NULL;
}
static bool c_callable_signature_admit(LirC *c, XrLirCallableType signature) {
    if (signature.throws && !c_type(c, signature.error_type)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "throwing callable requires an exact native error landing");
        return false;
    }
    if (!c_type(c,signature.result) || signature.result == XR_LIR_I64_CELL) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"callable result has no established native landing ABI"); return false;
    }
    for (uint32_t p = 0; p < signature.parameter_count; ++p) {
        XrLirCallableParameter parameter = signature.parameters[p];
        if (!c_callable_parameter_type(c,parameter)) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"callable parameter has no established native binding"); return false;
        }
    }
    return true;
}
static uint32_t c_callable_result_type(LirC *c, XrLirCallableType signature) {
    const XrtValuePlan *plan = NULL; uint32_t type = 0;
    XrLirValueLayoutKey key = {signature.result,signature.result == XR_LIR_ARRAY ? signature.result_element : 0,0};
    if (xr_lir_value_layouts_lookup(c->value_layouts,key,&plan,&type) != XR_LIR_VALUE_LAYOUT_OK)
        c_error(c,XR_LIR_C_INVALID_LIR,"callable result lost its common landing plan");
    return type;
}
/* Whether the owners of a value of this type depend on a tag in it. */
static bool c_value_tagged_owners(const LirC *, uint32_t type);
static bool c_callable_admit(LirC *c, const XrLirInstructionView *v) {
    if (c_i64_ref_point(c,v)) return true;
    c->callables = true;
    if (v->op == XR_LIR_FUNCTION_REF) {
        XrLirFunctionView target;
        xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&target);
        const bool owned = v->bits == XR_LIR_CLOSURE_OWNED;
        const bool assertion = target.kind == XR_LIR_FUNCTION_EXTERNAL && target.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION;
        if (target.kind != XR_LIR_FUNCTION_DEFINITION && !assertion) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "function value names no compiled definition"); return false;
        }
        XrLirClosureTarget closure;
        XrLirCallableType signature;
        if (xr_lir_closure_target_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&closure) != XR_LIR_OK ||
            !c_callable_type(c,closure.callable,&signature)) {
            c_error(c,XR_LIR_C_INVALID_LIR,"callable reference has no verified target signature"); return false;
        }
        if (!c_callable_signature_admit(c,signature)) return false;
        c->runtime |= owned;
        for (uint32_t p = 0; p < closure.capture_count; ++p) {
            XrLirType type = c_value_type(c,v->operands[p]);
            XrLirTypeLayout layout;
            if (owned) {
                if (xr_lir_environment_type(c->request->module, type)) continue;
                c_error(c,XR_LIR_C_UNSUPPORTED,"heap environment capture has no value plan"); return false;
            }
            /* The verifier proved that nothing here owns an owner that this
             * environment names. A field uses its common natural layout. */
            if (type == XR_LIR_I64_CELL || type == XR_LIR_STATE_REF || xr_lir_block_owner_type(c->request->module,type) ||
                xr_lir_inline_aggregate_type(c->request->module,type)) continue;
            if (xr_lir_type_layout(c->request->module,type,&layout) != XR_LIR_OK || layout.managed) {
                c_error(c,XR_LIR_C_UNSUPPORTED,"Frame capture requires an established borrowed payload lifetime"); return false;
            }
        }
        if (!c->callable_used) {
            void *memory = NULL;
            if (!c_resource(c,xr_compile_resources_calloc(c->request->resources,
                xr_lir_function_count(c->request->module),1,&memory))) return false;
            c->callable_used = memory;
        }
        c->callable_used[v->callee - 1] = 1;
        c_visit(c, v->callee);
    } else if (v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT ||
        v->op == XR_LIR_PROTECTED_I64_CALL) {
        XrLirCallableType signature;
        if (!c_callable_type(c,c_value_type(c,v->operands[0]),&signature)) {
            c_error(c,XR_LIR_C_INVALID_LIR,"indirect call has no verified value signature"); return false;
        }
        if (!c_callable_signature_admit(c,signature)) return false;
        if (v->op == XR_LIR_PROTECTED_I64_CALL) c->runtime = true;
    }
    return c_request_poll(c);
}
static void c_callable_parameters(LirC *c, XrLirCallableType signature, bool names) {
    for (uint32_t p = 0; p < signature.parameter_count && c_request_poll(c); ++p) {
        const char *type = c_callable_parameter_type(c, signature.parameters[p]);
        if (!type) { c_error(c, XR_LIR_C_UNSUPPORTED, "callable parameter has no native type"); return; }
        bool indirect = signature.parameters[p].mode != XR_PARAM_REF &&
            c_indirect_parameter(c, signature.parameters[p].type);
        c_format(c, indirect ? ", const %s *" : ", %s", type);
        if (names) c_format(c, " a%" PRIu32, p);
    }
    if (xr_lir_callable_invocation_source(&signature))
        c_text(c, names ? ", uint32_t invocation_source" : ", uint32_t");
}
static void c_callable_error_parameters(LirC *c, XrLirCallableType signature, bool owned, bool names) {
    if (!signature.throws) return;
    if (!owned && signature.result != XR_LIR_UNIT)
        c_format(c, ", %s *%s", c_type(c, signature.result), names ? "success" : "");
    c_format(c, ", %s *%s", c_type(c, signature.error_type), names ? "error" : "");
}
#include "xlir_c_callable_values.inc.c"
/* The synchronous i64 loan ABI carries a scalar in one signed word. Keep
 * the actual target typed bool and widen at the thunk, never by casting
 * incompatible function pointers. */
static bool c_callable_bool_word(XrLirCallableType signature) {
    return signature.result == XR_LIR_I1 && signature.parameter_count == 1 &&
        signature.parameters[0].type == XR_LIR_I64_REF;
}
static const char *c_callable_entry_result(LirC *c, XrLirCallableType signature, bool owned) {
    if (c_callable_bool_word(signature)) return "int64_t";
    return signature.throws ? "uint8_t" : owned ? "void" : c_type(c, signature.result);
}
/* The loop over the items that one lane of a batch claimed. A result with
 * owners arrives in home and moves on from there. One whose owners depend on a
 * tag has no slots in a frame and arrives where it stays. */
static void c_batch_lane(LirC *c, XrLirType callable) {
    XrLirCallableType signature;
    XR_CHECK(c_callable_type(c, callable, &signature), "a batch keeps the exact type of its callback");
    const bool owned = c_values_owned_type(c, signature.result), row = signature.result != XR_LIR_UNIT;
    const uint32_t type = owned ? c_callable_result_type(c, signature) : 0;
    const bool placed = type && c_value_tagged_owners(c, type);
    c_format(c, "static void xrl_batch_lane_%" PRIu32 "(const XrtFunction *body, XrtInlineValueHome home, uint32_t lane,\n"
        "    int64_t start, uint64_t begin, uint64_t end, unsigned char *output, uint32_t source) {\n"
        "    (void)home; (void)lane; (void)output; (void)source;\n"
        "    const XrlFnEntry *entry = (const XrlFnEntry *)body->entry;\n", callable);
    if (type)
        c_format(c, "    XrlLandingValue_%" PRIu32 " landing = {home.frame, home.first_owner, home.value};\n", type);
    c_text(c, "    for (uint64_t index = begin; index < end; ++index) {\n        ");
    if (placed) c_text(c, "landing.destination = (void *)(output + (size_t)index * sizeof(*landing.destination));\n        ");
    if (row && !type) c_format(c, "%s row = ", c_type(c, signature.result));
    c_format(c, "entry->s%" PRIu32 "(body->environment, %s%sstart + (int64_t)index);\n", callable,
        type ? "landing, " : "", signature.parameter_count == 2 ? "(int64_t)lane, " : "");
    if (type && !placed)
        c_text(c, "        memcpy(output + (size_t)index * sizeof(*landing.destination), landing.destination, sizeof(*landing.destination));\n"
            "        memset(landing.destination, 0, sizeof(*landing.destination));\n");
    if (row && !type) c_text(c, "        memcpy(output + (size_t)index * sizeof(row), &row, sizeof(row));\n");
    c_text(c, "    }\n}\n");
}
static void c_callable_types(LirC *c) {
    if (!c->callables) return;
    /* Moving the pending path out of a thunk keeps its hot path small enough to
     * inline into the caller's loop. GCC and clang need the hint; MSVC also wants
     * the scalar result returned without building a task step. */
    if (c->step_callables)
        c_text(c, "#if defined(__GNUC__)\n"
            "#define XRL_GUARDED_STEP_OUTLINE static __attribute__((noinline))\n"
            "#define XRL_PURE_STEP_OUTLINE XRL_GUARDED_STEP_OUTLINE\n"
            "#define XRL_STEP_EXPECT(test, hot) __builtin_expect((test), (hot))\n"
            "#elif defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__)\n"
            "#define XRL_PURE_STEP_OUTLINE static __declspec(noinline)\n"
            "#define XRL_SCALAR_STEP_RETURN 1\n#endif\n"
            "#ifndef XRL_STEP_EXPECT\n#define XRL_STEP_EXPECT(test, hot) (test)\n#endif\n");
    bool opened = false;
    for (uint32_t t = 0; t < c->constructed_count && c_request_poll(c); ++t) {
        if (c->constructed_types[t].shape.kind != XR_LIR_TYPE_CALLABLE || !c->constructed_types[t].layout.size) continue;
        XrLirCallableType signature;
        XR_CHECK(c_callable_type(c, XR_LIR_TYPE_COUNT + t, &signature), "receiving callable has its exact signature");
        if (!c_callable_signature_admit(c,signature)) return;
        if (!opened) { c_text(c, "typedef struct XrlFnEntry { union {\n"); opened = true; }
        bool owned = c_values_owned_type(c,signature.result);
        c_format(c, "    %s (*s%" PRIu32 ")(uintptr_t", c_callable_entry_result(c, signature, owned), XR_LIR_TYPE_COUNT + t);
        if (owned) c_format(c,", XrlLandingValue_%" PRIu32,c_callable_result_type(c,signature));
        c_callable_parameters(c, signature, false);
        c_callable_error_parameters(c, signature, owned, false);
        c_text(c, ");\n");
    }
    if (opened) {
        c_text(c, "};\n");
        bool steps = false;
        for (uint32_t t = 0; t < c->constructed_count; ++t) {
            if (!c->constructed_types[t].step_callable) continue;
            if (!steps) c_text(c, "union {\n");
            steps = true;
            XrLirCallableType signature;
            c_callable_type(c, XR_LIR_TYPE_COUNT + t, &signature);
            const LirCStepResult result = c_callable_step_signature(c, &signature);
            c_format(c, "    %s (*k%" PRIu32 ")(uintptr_t", result == LIR_C_STEP_WORD ? "XrlStepValue" : "XrtTaskStep",
                XR_LIR_TYPE_COUNT + t);
            c_callable_parameters(c, signature, false);
            c_text(c, result == LIR_C_STEP_PLACED ? ", XrlDirectStepResult *, XrlDirectStepResult ***);\n" :
                result == LIR_C_STEP_OWNER ? ");\n" : ", XrlColdStep *);\n");
        }
        if (steps) c_text(c, "};\n");
        c_text(c, "} XrlFnEntry;\n");
    }
    for (uint32_t t = 0; t < c->constructed_count && c_request_poll(c); ++t)
        if (c->constructed_types[t].batch_callable) c_batch_lane(c, XR_LIR_TYPE_COUNT + t);
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        uint32_t id = c->closure[n];
        if (!c->callable_used || !c->callable_used[id - 1]) continue;
        XrLirFunctionView target;
        xr_lir_function_view(c->request->module, (XrLirFunction){c->request->module,id}, &target);
        XrLirClosureTarget closure = {0};
        if (xr_lir_closure_target_view(c->request->module, (XrLirFunction){c->request->module,id}, &closure) != XR_LIR_OK ||
            !closure.callable || !closure.capture_count) continue;
        uint32_t environment = c_callable_environment(c,id);
        if (environment) {
            c_format(c,"typedef XrlValue_%" PRIu32 " XrlFnEnv_%" PRIu32 ";\n",environment,id);
            continue;
        }
        c_format(c, "typedef struct XrlFnEnv_%" PRIu32 " {\n", id);
        uint32_t count = closure.capture_count + closure.state_capture;
        for (uint32_t p = 0; p < count; ++p) {
            uint32_t actual = p < closure.capture_count ? p : target.parameter_count - 1;
            c_format(c, "    %s c%" PRIu32 ";\n", c_type(c,target.parameter_types[actual]), p);
        }
        c_format(c, "} XrlFnEnv_%" PRIu32 ";\n", id);
    }
}
/* Keep both fresh-entry specialization and guard outlining within the LIR
 * inliner's existing small-function bounds. Larger functions use the host
 * compiler's ordinary inlining heuristic. */
static bool c_small_callable_body(const XrLirFunctionData *f) {
    if (f->block_count > 16 || f->value_count > 128) return false;
    uint32_t room = 256;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        if (f->blocks[b].instruction_count > room) return false;
        room -= f->blocks[b].instruction_count;
    }
    return true;
}
static const char *c_callable_step_body(const LirC *c) {
    const XrLirFunctionData *f = &c->request->module->functions[c->function.id - 1];
    return c_small_callable_body(f) ? "XRL_STEP_BODY" : "static inline";
}

typedef struct LirCCallableGuard {
    const XrLirInstructionView *test;
    uint32_t hot_block;
    bool when_true;
} LirCCallableGuard;

static bool c_block_suspends(const LirC *c, const XrLirBlockData *block) {
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (v->op != XR_LIR_CALL_INDIRECT && c_task_boundary(c,v)) return true;
    }
    return false;
}

/* Only repeat a comparison of immutable initial formals. On the other side
 * of that comparison the host compiler can fold the same test inside the
 * original step body, avoiding the outlined suspension's stack prologue. */
static LirCCallableGuard c_callable_step_guard(const LirC *c, const XrLirFunctionData *f) {
    const XrLirBlockData *entry = &f->blocks[f->entry-1];
    if (entry->instruction_count != 2 || !c_small_callable_body(f)) return (LirCCallableGuard){0};
    const XrLirInstructionView *test = &entry->instructions[0].view, *branch = &entry->instructions[1].view;
    if (test->op != XR_LIR_ICMP || branch->op != XR_LIR_CONDBR || branch->operands[0] != test->result)
        return (LirCCallableGuard){0};
    for (uint32_t a = 0; a < 2; ++a) {
        uint32_t id = test->operands[a];
        if (!id || id > f->parameter_count || f->parameters[id-1] != id) return (LirCCallableGuard){0};
        XrLirType type = f->parameter_types[id-1];
        if (type < XR_LIR_I1 || type > XR_LIR_U64) return (LirCCallableGuard){0};
    }
    bool first = c_block_suspends(c,&f->blocks[branch->edges[0].target-1]);
    bool second = c_block_suspends(c,&f->blocks[branch->edges[1].target-1]);
    return (LirCCallableGuard){first != second ? test : NULL, branch->edges[first ? 1 : 0].target, first};
}

static void c_callable_step_argument(LirC *c, uint32_t parameter, uint32_t captures) {
    if (parameter<captures) c_format(c,"env->c%" PRIu32,parameter);
    else c_format(c,"a%" PRIu32,parameter-captures);
}

static const char *c_integer_binary_operator(XrLirOp op);

static void c_callable_scalar_operand(LirC *c, const XrLirFunctionData *f, uint32_t id,
    uint32_t captures) {
    if (id <= f->parameter_count) c_callable_step_argument(c,id-1,captures);
    else c_format(c,"s%" PRIu32,id);
}

/* Only a straight-line chain of modular scalar operations may
 * return without materializing a step. A NULL emitter only checks eligibility.
 * The small-function limit bounds this traversal even on a CFG backedge. */
static bool c_callable_scalar_path(LirC *c, const XrLirFunctionData *f, uint32_t block,
    uint32_t captures) {
    if (f->consumed_parameter_count ||
        (f->result != XR_LIR_I64 && f->result != XR_LIR_U64)) return false;
    for (uint32_t p=0; p<f->parameter_count; ++p) {
        if (f->parameters[p] != p+1 ||
            (f->parameter_types[p] != XR_LIR_I64 && f->parameter_types[p] != XR_LIR_U64)) return false;
    }
    for (uint32_t traversed=0; traversed<f->block_count; ++traversed) {
        const XrLirBlockData *b=&f->blocks[block-1];
        if (b->parameter_count) return false;
        for (uint32_t i=0; i<b->instruction_count; ++i) {
            const XrLirInstructionView *v=&b->instructions[i].view;
            if (v->op == XR_LIR_BR) {
                block=v->edges[0].target;
                break;
            }
            if (v->op == XR_LIR_RET) {
                if (c) {
                    c_text(c,"    return XRL_STEP_READY(xrt_task_scalar_from_u64((uint64_t)");
                    c_callable_scalar_operand(c,f,v->operands[0],captures);
                    c_text(c,"));\n");
                }
                return true;
            }
            const char *op=c_integer_binary_operator(v->op);
            if ((!op && v->op != XR_LIR_CONST) ||
                (v->type != XR_LIR_I64 && v->type != XR_LIR_U64)) return false;
            if (!c) continue;
            c_format(c,"    uint64_t s%" PRIu32 " = ",v->result);
            if (op) {
                c_text(c,"(uint64_t)");
                c_callable_scalar_operand(c,f,v->operands[0],captures);
                c_text(c,op);
                c_text(c,"(uint64_t)");
                c_callable_scalar_operand(c,f,v->operands[1],captures);
            } else c_format(c,"UINT64_C(%" PRIu64 ")",v->bits);
            c_format(c,"; (void)s%" PRIu32 ";\n",v->result);
        }
    }
    return false;
}

/* An argument for a body that a task runs as well, which reads tagged ones.
 * The environment and the caller keep what it names. */
static void c_callable_tagged_argument(LirC *c, XrLirType type, uint32_t parameter, uint32_t captures) {
    const bool callable = xr_lir_task_callable_argument(c->request->module, type), word = xr_lir_task_word_argument(type);
    if (callable) c_text(c, "{.kind=XRT_TASK_ARGUMENT_FUNCTION, .as.function=(const XrtFunction[]){");
    else c_format(c, "{.kind=XRT_TASK_ARGUMENT_%s, .as.%s=", c_task_argument_kind(c, type), c_task_argument_member(type));
    if (word) c_word_open(c, type);
    c_callable_step_argument(c, parameter, captures);
    c_text(c, word ? ")}" : callable ? "}}" : "}");
}

/* Enters the step body of a function value: its captures come from the
 * environment and its arguments from the entry. The step takes the State of
 * the execution apart from them and saves it through the normal homes. */
static void c_callable_step_body_call(LirC *c, uint32_t function, XrLirFunctionView target,
    XrLirClosureTarget closure, bool placed) {
    c_format(c,"xrl_step_body%" PRIu32 "(NULL, (XrtTaskResult){0}",function);
    const uint32_t non_state = target.parameter_count - closure.state_capture;
    const bool tagged = !c_step_struct_arguments(c,function) && c_tagged_arguments(c,function);
    if (non_state || placed) {
        if (c_step_struct_arguments(c,function))
            c_format(c,", &(XrlStepArgs%" PRIu32 "){",function);
        else c_text(c,tagged ? ", (const XrtTaskArgument[]){" : ", (const int64_t[]){");
        for (uint32_t p=0; p<non_state; ++p) {
            if (p) c_text(c,", ");
            if (tagged) c_callable_tagged_argument(c,target.parameter_types[p],p,closure.capture_count);
            else c_callable_step_argument(c,p,closure.capture_count);
        }
        if (placed) c_format(c, "%s.result_out=out, .result_pending=pending", non_state ? ", " : "");
        c_text(c,"}");
    }
    if (closure.state_capture) { c_text(c, ", "); c_callable_state_argument(c, function); }
    c_text(c,");\n");
}

static void c_callable_step_thunk(LirC *c, XrLirFunction function, XrLirFunctionView target,
    XrLirClosureTarget closure, XrLirCallableType signature, LirCCallableGuard guard, bool outlined) {
    const XrLirFunctionData *f=&c->request->module->functions[function.id-1];
    bool scalar=guard.test && c_callable_scalar_path(NULL,f,guard.hot_block,closure.capture_count);
    const char *outline=scalar ? "XRL_PURE_STEP_OUTLINE" : "XRL_GUARDED_STEP_OUTLINE";
    if (outlined) c_format(c,"#ifdef %s\n",outline);
    c_format(c,"%s XrlStepValue xrl_%s_thunk_%" PRIu32 "(uintptr_t context",
        outlined ? outline : "static", outlined ? "cold" : "step",function.id);
    c_callable_parameters(c,signature,true);
    c_text(c,", XrlColdStep *cold) {\n    (void)context;\n");
    if (closure.capture_count)
        c_format(c,"    const XrlFnEnv_%" PRIu32 " *env = (const void *)context;\n",function.id);
    if (guard.test && !outlined) {
        const XrLirInstructionView *test=guard.test;
        c_format(c,"#ifdef %s\n",outline);
        c_text(c,guard.when_true ? "    if (XRL_STEP_EXPECT((" : "    if (XRL_STEP_EXPECT(!(");
        c_callable_step_argument(c,test->operands[0]-1,closure.capture_count);
        c_format(c," %s ",c_predicates[test->predicate]);
        c_callable_step_argument(c,test->operands[1]-1,closure.capture_count);
        c_format(c,"), 0)) return xrl_cold_thunk_%" PRIu32 "(context",function.id);
        for (uint32_t p=0; p<signature.parameter_count; ++p) c_format(c,", a%" PRIu32,p);
        c_text(c,", cold);\n#endif\n");
        if (scalar) {
            c_text(c,"#ifdef XRL_SCALAR_STEP_RETURN\n");
            c_callable_scalar_path(c,f,guard.hot_block,closure.capture_count);
            c_text(c,"#else\n");
        }
    }
    c_text(c,"    XrtTaskStep step = ");
    c_callable_step_body_call(c,function.id,target,closure,false);
    c_text(c,"    if (step.failed || step.wait_for || step.result.kind != XRT_TASK_VALUE || step.result.failure) {\n"
        "        cold->step = step; return XRL_STEP_PENDING(cold);\n    }\n    return XRL_STEP_READY(step.result.value);\n");
    if (scalar && !outlined) c_text(c,"#endif\n");
    c_text(c,"}\n");
    if (outlined) c_text(c,"#endif\n");
}

/* A step whose result is no scalar returns it as the body does, so its entry
 * is the body behind the environment. */
static void c_callable_result_step_thunk(LirC *c, XrLirFunction function, XrLirFunctionView target,
    XrLirClosureTarget closure, XrLirCallableType signature, bool placed) {
    c_format(c, "static XrtTaskStep xrl_step_thunk_%" PRIu32 "(uintptr_t context", function.id);
    c_callable_parameters(c, signature, true);
    if (placed) c_text(c, ", XrlDirectStepResult *out, XrlDirectStepResult ***pending");
    c_text(c, ") {\n    (void)context;\n");
    if (closure.capture_count)
        c_format(c, "    const XrlFnEnv_%" PRIu32 " *env = (const void *)context;\n", function.id);
    c_text(c, "    return ");
    c_callable_step_body_call(c, function.id, target, closure, placed);
    c_text(c, "}\n");
}

static void c_callable_entries(LirC *c) {
    if (!c->callables) return;
    for (uint32_t n = 0; n < c->closure_count && c_request_poll(c); ++n) {
        XrLirFunction function = {c->request->module,c->closure[n]};
        if (!c->callable_used || !c->callable_used[function.id - 1]) continue;
        XrLirFunctionView target; XrLirClosureTarget closure = {0};
        xr_lir_function_view(c->request->module, function, &target);
        if (xr_lir_closure_target_view(c->request->module, function, &closure) != XR_LIR_OK || !closure.callable) continue;
        XrLirCallableType signature;
        XR_CHECK(c_callable_type(c,closure.callable,&signature), "closure target carries an admitted signature");
        bool owned = c_values_owned_type(c,signature.result);
        XrLirType step_type = 0;
        if (c->step_callables) {
            XrLirCallableForms receivers = c_step_receivers(c, closure.callable);
            /* Union members follow module order, independent of promise order. */
            for (uint32_t i = 0; i < receivers.count; ++i) {
                XrLirType type = receivers.types[i];
                if (c_callable_can_step(c, type) && (!step_type || type < step_type)) step_type = type;
            }
        }
        if (c_task_step(c, function.id)) {
            const XrLirFunctionData *f=&c->request->module->functions[function.id - 1];
            const LirCStepResult result = c_callable_step_signature(c, &signature);
            if (result != LIR_C_STEP_WORD) {
                c_callable_result_step_thunk(c, function, target, closure, signature, result == LIR_C_STEP_PLACED);
            } else {
                LirCCallableGuard guard = xr_lir_scoped_class_ref_target(c->request->module, f) ?
                    (LirCCallableGuard){0} : c_callable_step_guard(c, f);
                if (guard.test) c_callable_step_thunk(c,function,target,closure,signature,guard,true);
                c_callable_step_thunk(c,function,target,closure,signature,guard,false);
            }
            c_format(c, "static const XrlFnEntry xrl_entry_%" PRIu32 " = {.k%" PRIu32 "=xrl_step_thunk_%" PRIu32 "};\n",
                function.id, step_type, function.id);
            continue;
        }
        c_format(c, "static %s xrl_thunk_%" PRIu32 "(uintptr_t context",
            c_callable_entry_result(c, signature, owned), function.id);
        if (owned) c_format(c,", XrlLandingValue_%" PRIu32 " landing",c_callable_result_type(c,signature));
        c_callable_parameters(c,signature,true);
        c_callable_error_parameters(c, signature, owned, true);
        c_text(c, ") {\n    (void)context;\n");
        if (target.kind == XR_LIR_FUNCTION_EXTERNAL && target.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION) {
            c_text(c, "    (void)xrt_assert_check(xrt_exec_current(), a0, (const XrtStringBacking *)a1, invocation_source);\n}\n");
            c_format(c,"static const XrlFnEntry xrl_entry_%" PRIu32 " = {.s%" PRIu32 "=xrl_thunk_%" PRIu32 "};\n",
                function.id,closure.callable,function.id);
            continue;
        }
        if (xr_lir_callable_invocation_source(&signature)) c_text(c, "    (void)invocation_source;\n");
        if (closure.capture_count)
            c_format(c, "    const XrlFnEnv_%" PRIu32 " *env = (const void *)context;\n", function.id);
        bool void_result = !signature.throws && (signature.result == XR_LIR_UNIT || owned);
        c_text(c, void_result ? "    " : "    return ");
        c_function_name(c,function.id); c_text(c,"(");
        if (owned) c_text(c,"landing");
        for (uint32_t p = 0; p < target.parameter_count; ++p) {
            if (p || owned) c_text(c,", ");
            if (p < closure.capture_count) {
                if (c_indirect_parameter(c, target.parameter_types[p])) c_text(c, "&");
                c_format(c,"env->c%" PRIu32,p);
            }
            else if (closure.state_capture && p + 1 == target.parameter_count) c_callable_state_argument(c, function.id);
            else c_format(c,"a%" PRIu32,p-closure.capture_count);
        }
        if (signature.throws) {
            if (owned || target.parameter_count) c_text(c, ", ");
            if (!owned && signature.result != XR_LIR_UNIT) c_text(c, "success, ");
            c_text(c, "error");
        }
        c_text(c, void_result ? ");\n    return;\n}\n" : ");\n}\n");
        /* Only a scalar is worth a second entry. A caller that expects any
         * other result looks for the synchronous entry first. */
        if (c_callable_step_signature(c, &signature) != LIR_C_STEP_WORD) step_type = 0;
        if (step_type) {
            c_format(c, "static XrlStepValue xrl_step_thunk_%" PRIu32 "(uintptr_t context", function.id);
            c_callable_parameters(c, signature, true); c_text(c, ", XrlColdStep *cold) {\n    (void)cold;\n    ");
            const bool valued = signature.result != XR_LIR_UNIT;
            if (valued) {
                c_text(c, "const int64_t value = ");
                c_word_open(c, signature.result);
            }
            c_format(c, "xrl_thunk_%" PRIu32 "(context", function.id);
            for (uint32_t p = 0; p < signature.parameter_count; ++p) c_format(c,", a%" PRIu32,p);
            c_text(c, valued ? "));\n" : ");\n");
            /* The caller of a ready value does not look at the status. A
             * synchronous body that may suspend can return with a
             * cancellation pending, as its direct callers expect. */
            if (target.may_suspend)
                c_text(c, "    if (xrt_exec_current()->status != XRT_STATUS_OK) {\n"
                    "        cold->step = (XrtTaskStep){.failed=true};\n"
                    "        return XRL_STEP_PENDING(cold);\n    }\n");
            c_format(c, "    return XRL_STEP_READY(%s);\n}\n", valued ? "value" : "0");
        }
        c_format(c,"static const XrlFnEntry xrl_entry_%" PRIu32 " = {.s%" PRIu32 "=xrl_thunk_%" PRIu32,
            function.id,closure.callable,function.id);
        if (step_type) c_format(c,", .k%" PRIu32 "=xrl_step_thunk_%" PRIu32, step_type, function.id);
        c_text(c,"};\n");
    }
}
static void c_callable_declarations(LirC *c) {
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->request->module,c->function,b,&block); xr_lir_block_view(c->request->module,block,&view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v; xr_lir_instruction_view(c->request->module,block,n,&v);
            if (v.op == XR_LIR_CELL_NEW && v.type == XR_LIR_I64_CELL && !c_field_take(c, v.result) &&
                !c_inline_cell(c, v.result))
                c_format(c,"    int64_t xrl_cell_%" PRIu32 ";\n",v.result);
            if (v.op == XR_LIR_FUNCTION_REF && v.operand_count && !c_callable_state_context(c, &v))
                c_format(c,"    XrlFnEnv_%" PRIu32 " xrl_env_%" PRIu32 ";\n",v.callee,v.result);
        }
    }
}
static void c_callable_entry(LirC *c, uint32_t value, bool step) {
    c_text(c,"((const XrlFnEntry *)"); c_value(c,value);
    c_format(c,".entry)->%c%" PRIu32 "(",step ? 'k' : 's',c_value_type(c,value));
    c_value(c,value); c_text(c,".environment");
}
static void c_callable_landing(LirC *c, uint32_t destination) {
    const XrLirValueHome *home = &c->homes->values[destination];
    c_format(c,", (XrlLandingValue_%" PRIu32 "){xrl_frame, ",home->type);
    if (home->value_home) c_text(c, "SIZE_MAX,\n");
    else c_format(c, "%zu,\n", home->first_owner);
    c_format(c,"        (void *)((unsigned char *)xrl_payload + %zu)}", home->offset);
}
static void c_callable_invocation(LirC *c, const XrLirInstructionView *v, uint32_t source, bool step) {
    bool owned = v->result && c_values_owned_type(c,v->type);
    XrLirCallableType signature;
    if (!c_callable_type(c, c_value_type(c, v->operands[0]), &signature)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "indirect call lost its signature");
        return;
    }
    if (!step && c_callable_bool_word(signature)) c_text(c, "0 != ");
    c_callable_entry(c, v->operands[0], step);
    if (owned && !step) c_callable_landing(c, v->result);
    for (uint32_t p = 1; p < v->operand_count; ++p) {
        c_text(c, ", ");
        c_passed_argument(c, v, signature.parameters[p - 1].type, p);
    }
    if (xr_lir_callable_invocation_source(&signature))
        c_format(c, ", UINT32_C(%" PRIu32 ")", source);
    if (!step) return;
    const LirCStepResult result = c_callable_step_signature(c, &signature);
    if (result != LIR_C_STEP_OWNER)
        c_text(c, result == LIR_C_STEP_PLACED ? ", &xrl_immediate, &xrl_pending" : ", &cold");
}
/* A call of the synchronous entry of a function value. The frame of an owned
 * result is open, and the consumed arguments have left their homes. */
static void c_callable_direct_call(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    const bool owned = v->result && c_values_owned_type(c,v->type);
    c_text(c,"    "); if (v->result && !owned) { c_value(c,v->result); c_text(c," = "); }
    c_callable_invocation(c,v,source,false);
    c_text(c,");\n");
    if (c->runtime && !c_failure_status(c) && c_call_may_cancel(c, v)) c_status_leave(c, "    ");
}
static void c_state_uninitialized(LirC *, uint32_t);
/* The error that the call on the second edge delivers. */
static XrLirType c_invoked_error(LirC *c, const XrLirInstructionView *v) {
    XrLirCallableType signature;
    if (v->op != XR_LIR_INVOKE_INDIRECT) return c->request->module->functions[v->callee - 1].error;
    XR_CHECK(c_callable_type(c, c_value_type(c, v->operands[0]), &signature) && signature.throws,
        "verified indirect Invoke has its exact throwing signature");
    return signature.error_type;
}
static void c_callable_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (v->result && c_field_take(c, v->result)) return;
    if (c_i64_ref_point(c,v)) {
        uint32_t reference = v->operands[0];
        c_text(c,"    { XrlI64Ref ref = "); c_value(c,reference); c_text(c,";\n");
        c_text(c,"    if (ref.module && !xrt_module_reference_ready(ref.module))\n");
        c_state_uninitialized(c, source);
        if (v->op == XR_LIR_CELL_READ) c_format(c,"    v%" PRIu32 " = *ref.address;\n",v->result);
        else {
            c_text(c,"    *ref.address = "); c_value(c,v->operands[1]); c_text(c,";\n");
        }
        c_text(c,"    }\n");
        return;
    }
    if (v->op == XR_LIR_FUNCTION_REF) {
        const bool state_context = c_callable_state_context(c, v);
        /* Beside an environment of the same function the state has no field. */
        const uint32_t fields = c_callable_environment(c, v->callee) ?
            c->request->module->functions[v->callee - 1].closure.capture_count : v->operand_count;
        for (uint32_t p = 0; !state_context && p < fields; ++p) {
            c_format(c,"    xrl_env_%" PRIu32 ".c%" PRIu32 " = ",v->result,p);
            c_value(c,v->operands[p]); c_text(c,";\n");
        }
        if (v->bits == XR_LIR_CLOSURE_OWNED) {
            c_callable_owned_constructor(c,v,source); return;
        }
        c_format(c,"    v%" PRIu32 " = (XrtFunction){&xrl_entry_%" PRIu32 ", ",v->result,v->callee);
        if (state_context) {
            /* A function that any worker may run reads constants only, through
             * the view of the modules that all workers have. */
            XrLirCallableType signature;
            const bool sendable = c_callable_type(c, v->type, &signature) && (signature.flags & XR_LIR_CALLABLE_SENDABLE);
            c_text(c, sendable ? "(uintptr_t)xrt_module_worker_view(" : "(uintptr_t)(");
            c_value(c, v->operands[0]);
            c_text(c, ")");
        } else if (v->operand_count) c_format(c, "(uintptr_t)&xrl_env_%" PRIu32, v->result);
        else c_text(c, "0");
        c_text(c,", NULL};\n");
    } else if (v->op == XR_LIR_PROTECTED_I64_CALL) {
        c->leave_edge = c_failure_status(c);
        c_format(c, "    v%" PRIu32 " = xrt_native_protected_i64_call(", v->result);
        c_value(c, v->operands[1]);
        c_text(c, ", ((const XrlFnEntry *)");
        c_value(c, v->operands[0]);
        c_format(c, ".entry)->s%" PRIu32 ", ", c_value_type(c, v->operands[0]));
        c_value(c, v->operands[0]);
        c_format(c, ".environment, UINT32_C(%" PRIu32 "))%s;\n", source, v->type == XR_LIR_I1 ? " != 0" : "");
        c_status_leave(c, "    ");
    } else if (v->op == XR_LIR_CALL_INDIRECT) {
        if (v->result && c_values_owned_type(c, v->type)) c_values_ensure(c, source);
        const bool moved = c_consumed_arguments_begin(c, v);
        c_callable_direct_call(c, v, source);
        c_consumed_arguments_end(c, moved);
    } else if (v->op == XR_LIR_FUNCTION_WEAKEN) {
        if (c->homes && c->homes->values[v->result].owner_count) {
            c_values_replace_begin(c,v->result,source); c_text(c,"&"); c_value(c,v->operands[0]); c_values_replace_end(c,source);
        } else {
            c_text(c,"    "); c_value(c,v->result); c_text(c," = "); c_value(c,v->operands[0]); c_text(c,";\n");
        }
    } else if (v->op == XR_LIR_CELL_NEW) {
        XR_CHECK(v->type==XR_LIR_I64_CELL,"only a scalar Cell lives in the C frame");
        if (c_inline_cell(c, v->result)) {
            if (!c_inline_cell_local(c, v->result)) c_values_ensure(c, source);
            c_text(c, "    *"); c_value(c, v->result); c_text(c, " = "); c_value(c, v->operands[0]); c_text(c, ";\n");
            return;
        }
        c_format(c,"    xrl_cell_%" PRIu32 " = ",v->result); c_value(c,v->operands[0]);
        c_format(c,";\n    v%" PRIu32 " = &xrl_cell_%" PRIu32 ";\n",v->result,v->result);
    } else if (v->op == XR_LIR_CELL_READ) {
        c_format(c,"    v%" PRIu32 " = *",v->result); c_value(c,v->operands[0]); c_text(c,";\n");
    } else if (v->op == XR_LIR_CELL_WRITE) {
        c_text(c,"    *"); c_value(c,v->operands[0]); c_text(c," = "); c_value(c,v->operands[1]); c_text(c,";\n");
    }
}
