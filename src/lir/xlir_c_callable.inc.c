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
        if (types[p] == XR_LIR_U64 || types[p] == XR_LIR_ARRAY || types[p] == XR_LIR_ARRAY_REF ||
            c_net_conn_wrapper(c->request->module, types[p]) || c_callable_type(c, types[p], NULL)) return true;
    return false;
}
static bool c_callable_can_step(const LirC *c, XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT && c->constructed_types[type - XR_LIR_TYPE_COUNT].step_callable;
}
static bool c_callable_fact(LirC *c, uint32_t value, XrLirCallableValueFact *output) {
    XrLirCallableFunctionFacts facts = {0};
    if (xr_lir_callable_facts_function(c->request->module->callable_facts,c->function.id,&facts) != XR_LIR_OK ||
        !value || value > facts.value_count || !facts.values || !facts.values[value].type) {
        c_error(c,XR_LIR_C_INVALID_LIR,"callable value lost its final constructor fact"); return false;
    }
    *output = facts.values[value];
    return true;
}
static void c_callable_events_prepare(LirC *c) {
    xr_compile_resources_free(c->callable_events); c->callable_events = NULL; c->callable_scope_event = 0;
    if (!c->homes || !c->callables) return;
    bool found = false;
    for (size_t i = 0; i < c->homes->event_count && c_request_poll(c); ++i)
        found |= c->homes->events[i].kind == XR_LIR_OWNERSHIP_CALLABLE_VALUE;
    if (!found || !c_request_poll(c)) return;
    void *memory = NULL;
    if (!c_resource(c,xr_compile_resources_calloc(c->request->resources,(size_t)c->view.value_count + 1,
        sizeof(*c->callable_events),&memory))) return;
    c->callable_events = memory;
    for (size_t i = 0; i < c->homes->event_count && c_request_poll(c); ++i) {
        const XrLirHomeEvent *event = &c->homes->events[i];
        if (event->kind != XR_LIR_OWNERSHIP_CALLABLE_VALUE) continue;
        if (!event->source || event->source > c->view.value_count || c->callable_events[event->source]) {
            c_error(c,XR_LIR_C_INVALID_LIR,"callable value has no unique final event"); return;
        }
        ((const XrLirHomeEvent **)c->callable_events)[event->source] = event;
    }
}
static const XrLirHomeEvent *c_callable_event(LirC *c, uint32_t value) {
    const XrLirHomeEvent *event = c->callable_events && value <= c->view.value_count ? c->callable_events[value] : NULL;
    if (!event) c_error(c,XR_LIR_C_INVALID_LIR,"callable production has no final transport event");
    return event;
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
        v->op == XR_LIR_INVOKE_INDIRECT || v->op == XR_LIR_PROTECTED_I64_CALL || v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE || xr_lir_guarded_call(v->op) ||
        v->op == XR_LIR_FUNCTION_WEAKEN || v->op == XR_LIR_FUNCTION_SCOPE_ENTER ||
        v->op == XR_LIR_FUNCTION_SCOPE_LEAVE || v->op == XR_LIR_FUNCTION_BIND ||
        (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_I64_CELL) ||
        ((v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) &&
         c_value_type(c, v->operands[0]) == XR_LIR_I64_CELL) || c_i64_ref_point(c,v);
}
static bool c_class_callback_target(const LirC *c, uint32_t function) {
    const XrLirModule *module = c->request->module;
    const XrLirFunctionData *body = &module->functions[function - 1];
    XrLirCallableType signature;
    if (!body->closure.callable || body->closure.state_capture || body->consumed_parameter_count ||
        body->parameter_count != body->closure.capture_count + 1 ||
        xr_lir_callable_type_view(module, body->closure.callable, &signature) != XR_LIR_OK ||
        !xr_lir_class_callback_signature(module, &signature)) return false;
    for (uint32_t p = 0; p < body->closure.capture_count; ++p)
        if (body->parameter_types[p] != XR_LIR_I64) return false;
    return true;
}

static const char *c_callable_parameter_type(LirC *c, XrLirCallableParameter parameter) {
    if (parameter.mode != XR_PARAM_REF) return c_type(c, parameter.type);
    if (xr_lir_class_ref_payload(c->request->module, parameter.type)) return "XrtPlace";
    if (parameter.type == XR_LIR_I64_REF) return "XrlI64Ref";
    if (parameter.type == XR_LIR_ARRAY || parameter.type == XR_LIR_MAP_STRING_I64 || parameter.type == XR_LIR_SET_I64) return "XrtPlace";
    return NULL;
}
static bool c_callable_signature_admit(LirC *c, XrLirCallableType signature) {
    if (signature.throws && (!xr_lir_internal_throwing_callable_abi(c->request->module, &signature) ||
        !c_type(c, signature.error_type))) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "throwing callable requires an exact native error landing");
        return false;
    }
    if (!c_type(c,signature.result) || signature.result == XR_LIR_I64_CELL) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"callable result has no established native landing ABI"); return false;
    }
    for (uint32_t p = 0; p < signature.parameter_count; ++p) {
        XrLirCallableParameter parameter = signature.parameters[p];
        if (parameter.mode == XR_PARAM_MOVE &&
            (c_managed_leaf(parameter.type) || xr_lir_boxed_type(c->request->module,parameter.type) ||
             c_callable_type(c,parameter.type,NULL))) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"owned callable parameters require lifetime transport"); return false;
        }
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
static bool c_callable_admit(LirC *c, const XrLirInstructionView *v) {
    if (c_i64_ref_point(c,v)) return true;
    c->callables = true;
    if (v->op == XR_LIR_FUNCTION_REF) {
        XrLirFunctionView target;
        xr_lir_function_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&target);
        XrLirCallableValueFact fact;
        if (!c_callable_fact(c,v->result,&fact)) return false;
        if (fact.kind != XR_LIR_SCOPED_VALUE_FUNCTION || fact.type != v->type ||
            fact.operation != v->op || fact.constructor_storage != v->bits || fact.known_target != v->callee ||
            fact.block != c->block || fact.instruction != c->instruction || fact.capture_count != v->operand_count) {
            c_error(c,XR_LIR_C_INVALID_LIR,"callable constructor changed after its final facts were sealed"); return false;
        }
        bool owned = fact.transport == XR_LIR_CALLABLE_TRANSPORT_OWNED;
        bool assertion = target.kind == XR_LIR_FUNCTION_EXTERNAL && target.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION;
        if ((fact.transport != XR_LIR_CALLABLE_TRANSPORT_FRAME && !owned) ||
            (target.kind != XR_LIR_FUNCTION_DEFINITION && !assertion)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "escaping callable environments require owned lifetime transport");
            return false;
        }
        XrLirClosureTarget closure;
        XrLirCallableType signature;
        if (xr_lir_closure_target_view(c->request->module,(XrLirFunction){c->request->module,v->callee},&closure) != XR_LIR_OK ||
            !c_callable_type(c,closure.callable,&signature)) {
            c_error(c,XR_LIR_C_INVALID_LIR,"callable reference has no verified target signature"); return false;
        }
        if (!c_callable_signature_admit(c,signature)) return false;
        if (owned && closure.state_capture) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"escaping State captures require an admitted acyclic lifetime"); return false;
        }
        c->runtime |= owned;
        if (v->operand_count) {
            if (!owned && fact.constructor_may_repeat) {
                c_error(c,XR_LIR_C_UNSUPPORTED,"reentered Frame environments require independent capture snapshots"); return false;
            }
            for (uint32_t p = 0; p < v->operand_count; ++p) {
                XrLirType type = c_value_type(c,v->operands[p]); XrLirTypeLayout layout;
                if (owned) {
                    bool scalar = type == XR_LIR_I1 || type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_U64 || type == XR_LIR_F64;
                    bool callable = c_callable_type(c,type,NULL);
                    if (callable) {
                        XrLirCallableValueFact capture;
                        if (!c_callable_fact(c,v->operands[p],&capture)) return false;
                        if (capture.transport != XR_LIR_CALLABLE_TRANSPORT_OWNED && capture.transport != XR_LIR_CALLABLE_TRANSPORT_BORROW) {
                            c_error(c,XR_LIR_C_UNSUPPORTED,"escaping callable capture has no owning lifetime"); return false;
                        }
                    }
                    if (!scalar && type != XR_LIR_STRING && type != XR_LIR_MAP_STRING_I64 &&
                        type != XR_LIR_ATOMIC_I64 && !callable && !c_cell_type(c,type,NULL) &&
                        !xr_lir_json_scalar_type(c->request->module,type)) {
                        c_error(c,XR_LIR_C_UNSUPPORTED,"escaping capture has no admitted environment value plan"); return false;
                    }
                    continue;
                }
                if (type == XR_LIR_I64_CELL || type == XR_LIR_STATE || type == XR_LIR_STATE_REF ||
                    c_callable_type(c,type,NULL) || c_cell_type(c,type,NULL)) continue;
                /* The emitted Frame field uses its common natural layout.
                 * With no owner leaves it needs only a value snapshot. */
                if (xr_lir_inline_aggregate_type(c->request->module,type) &&
                    !xr_lir_boxed_type(c->request->module,type)) continue;
                if (xr_lir_type_layout(c->request->module,type,&layout) != XR_LIR_OK || layout.managed) {
                    c_error(c,XR_LIR_C_UNSUPPORTED,"Frame capture requires an established borrowed payload lifetime"); return false;
                }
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
        v->op == XR_LIR_PROTECTED_I64_CALL || v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE || xr_lir_guarded_call(v->op)) {
        XrLirCallableType signature;
        if (!c_callable_type(c,c_value_type(c,v->operands[0]),&signature)) {
            c_error(c,XR_LIR_C_INVALID_LIR,"indirect call has no verified value signature"); return false;
        }
        if (!c_callable_signature_admit(c,signature)) return false;
        if (v->op == XR_LIR_PROTECTED_I64_CALL || v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE || xr_lir_guarded_call(v->op)) c->runtime = true;
        if (v->op == XR_LIR_GUARDED_I64_CALL && v->type == XR_LIR_I1) c->guarded_predicate = true;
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
static bool c_status_signature(LirC *c, uint32_t id);
/* Marks the callable types a function value is called through with a
 * failure edge after the call: their values carry a status entry, which
 * takes the execution context and leaves a failure in its status. */
static void c_status_callable_types(LirC *c) {
    const XrLirModule *m = c->request->module;
    for (uint32_t id = 1; id <= m->function_count && c_request_poll(c); ++id) {
        const XrLirFunctionData *f = &m->functions[id - 1];
        if (f->kind != XR_LIR_FUNCTION_DEFINITION || !f->recovered) continue;
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t i = 0; i + 1 < f->blocks[b].instruction_count; ++i) {
                const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
                if (v->op != XR_LIR_CALL_INDIRECT || f->blocks[b].instructions[i + 1].view.op != XR_LIR_FAIL_STATUS)
                    continue;
                XrLirType type = f->values[v->operands[0] - 1].type;
                if (type < XR_LIR_TYPE_COUNT || type - XR_LIR_TYPE_COUNT >= c->constructed_count) continue;
                c->constructed_types[type - XR_LIR_TYPE_COUNT].status_callable = true;
                c->status_callables = true;
            }
    }
}
/* This entry returns a managed task result on completion as well as a full
 * continuation on suspension. Its sole string argument is borrowed on entry. */
static bool c_string_step_signature(XrLirCallableType signature) {
    return !signature.throws && signature.result == XR_LIR_STRING && signature.parameter_count == 1 &&
        signature.parameters[0].type == XR_LIR_STRING && signature.parameters[0].mode == XR_PARAM_READ &&
        !signature.parameters[0].escaping;
}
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
static void c_callable_types(LirC *c) {
    if (!c->callables) return;
    c_status_callable_types(c);
    /* Preserve the ordinary predicate ABI. The existing guard invokes its
     * signed-word entry synchronously and never keeps the adapter context. */
    if (c->guarded_predicate) {
        c_format(c, "typedef struct XrlPredicate { %s (*entry)(uintptr_t, int64_t); uintptr_t environment; } XrlPredicate;\n",
            c_type(c, XR_LIR_I1));
        c_text(c, "static int64_t xrl_predicate_word(uintptr_t context, int64_t value) {\n"
            "    const XrlPredicate *predicate = (const XrlPredicate *)context;\n"
            "    return predicate->entry(predicate->environment, value);\n}\n");
    }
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
            bool class_result = xr_lir_class_callback_signature(c->request->module, &signature);
            bool string_result = c_string_step_signature(signature);
            c_format(c, "    %s (*k%" PRIu32 ")(uintptr_t", (class_result || string_result) ? "XrtTaskStep" : "XrlStepValue", XR_LIR_TYPE_COUNT + t);
            c_callable_parameters(c, signature, false);
            c_text(c, class_result ? ", XrlDirectStepResult *, XrlDirectStepResult ***);\n" :
                string_result ? ");\n" : ", XrlColdStep *);\n");
        }
        if (steps) c_text(c, "};\n");
        bool statuses = false;
        for (uint32_t t = 0; t < c->constructed_count; ++t) {
            if (!c->constructed_types[t].status_callable) continue;
            XrLirCallableType signature;
            c_callable_type(c, XR_LIR_TYPE_COUNT + t, &signature);
            bool owned = c_values_owned_type(c, signature.result);
            if (signature.throws) {
                c_error(c, XR_LIR_C_UNSUPPORTED, "function value status entry with a business error");
                return;
            }
            if (!statuses) c_text(c, "union {\n");
            statuses = true;
            c_format(c, "    %s (*r%" PRIu32 ")(XrtExec *, uintptr_t", owned ? "void" : c_type(c, signature.result),
                XR_LIR_TYPE_COUNT + t);
            if (owned) c_format(c, ", XrlLandingValue_%" PRIu32, c_callable_result_type(c, signature));
            c_callable_parameters(c, signature, false); c_text(c, ");\n");
        }
        if (statuses) c_text(c, "};\n");
        c_text(c, "} XrlFnEntry;\n");
    }
    for (uint32_t t = 0; t < c->constructed_count && c_request_poll(c); ++t) {
        if (!c->constructed_types[t].string_map_callable) continue;
        XrLirType callable = XR_LIR_TYPE_COUNT + t;
        XrLirCallableType signature;
        XR_CHECK(c_callable_type(c, callable, &signature), "the string mapper retains its exact callable");
        uint32_t type = c_callable_result_type(c, signature);
        c_format(c, "static void xrl_string_map_lane_%" PRIu32 "(const XrtFunction *body, XrtInlineValueHome home, "
            "int64_t start, uint64_t begin, uint64_t end, unsigned char *output, uint32_t source) {\n",
            callable);
        c_format(c, "    void (*map)(uintptr_t, XrlLandingValue_%" PRIu32 ", int64_t) = ((const XrlFnEntry *)body->entry)->s%" PRIu32 ";\n"
            "    XrlLandingValue_%" PRIu32 " landing = {home.frame, home.first_owner, home.value};\n"
            "    XrtExec *exec = xrt_exec_current();\n"
            "    (void)source;\n",
            type, callable, type);
        c_text(c, "    for (uint64_t index = begin; index < end; ++index) {\n"
            "        map(body->environment, landing, start + (int64_t)index);\n"
            "        if (exec->status != XRT_STATUS_OK) return;\n"
            "        XrtManagedHeader *value = xrt_managed_home_take((XrtManagedHeader **)home.value);\n"
            "        memcpy(output + (size_t)index * sizeof(value), &value, sizeof(value));\n"
            "    }\n}\n");
    }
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

/* Only a straight-line, cleanup-free chain of modular scalar operations may
 * return without materializing a step. A NULL emitter only checks eligibility.
 * The small-function limit bounds this traversal even on a CFG backedge. */
static bool c_callable_scalar_path(LirC *c, const XrLirFunctionData *f, uint32_t block,
    uint32_t captures) {
    if (f->has_cleanups || f->consumed_parameter_count ||
        (f->result != XR_LIR_I64 && f->result != XR_LIR_U64)) return false;
    for (uint32_t p=0; p<f->parameter_count; ++p) {
        if (f->parameters[p] != p+1 ||
            (f->parameter_types[p] != XR_LIR_I64 && f->parameter_types[p] != XR_LIR_U64)) return false;
    }
    for (uint32_t traversed=0; traversed<f->block_count; ++traversed) {
        const XrLirBlockData *b=&f->blocks[block-1];
        if (b->parameter_count || b->cleanup) return false;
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
    c_format(c,"    XrtTaskStep step = xrl_step_body%" PRIu32 "(NULL, (XrtTaskResult){0}",function.id);
    const uint32_t non_state = target.parameter_count - closure.state_capture;
    if (non_state) {
        if (xr_lir_scoped_class_ref_target(c->request->module, f) || c_step_typed_arguments(c,non_state,target.parameter_types))
            c_format(c,", &(XrlStepArgs%" PRIu32 "){",function.id);
        else c_text(c,", (const int64_t[]){");
        for (uint32_t p=0; p<non_state; ++p) {
            if (p) c_text(c,", ");
            c_callable_step_argument(c,p,closure.capture_count);
        }
        c_text(c,"}");
    }
    /* The step takes the execution's actual State separately from its
     * physical argument vector and saves it through the normal homes. */
    if (closure.state_capture) c_text(c, ", (XrtModuleState *)context");
    c_text(c,");\n    if (step.failed || step.wait_for || step.result.kind != XRT_TASK_VALUE || step.result.failure) {\n"
        "        cold->step = step; return XRL_STEP_PENDING(cold);\n    }\n    return XRL_STEP_READY(step.result.value);\n");
    if (scalar && !outlined) c_text(c,"#endif\n");
    c_text(c,"}\n");
    if (outlined) c_text(c,"#endif\n");
}

static void c_callable_class_step_thunk(LirC *c, XrLirFunction function, XrLirClosureTarget closure,
    XrLirCallableType signature) {
    c_format(c, "static XrtTaskStep xrl_step_thunk_%u(uintptr_t context", function.id);
    c_callable_parameters(c, signature, true);
    c_text(c, ", XrlDirectStepResult *out, XrlDirectStepResult ***pending) {\n    (void)context;\n");
    if (closure.capture_count)
        c_format(c, "    const XrlFnEnv_%u *env = (const void *)context;\n", function.id);
    c_format(c, "    return xrl_step_body%u(NULL, (XrtTaskResult){0}, &(XrlStepArgs%u){", function.id, function.id);
    for (uint32_t p = 0; p <= closure.capture_count; ++p) {
        if (p) c_text(c, ", ");
        c_callable_step_argument(c, p, closure.capture_count);
    }
    c_text(c, ", .result_out=out, .result_pending=pending});\n}\n");
}

/* A non-suspending implementation still has a synchronous entry when called
 * through its original bound. Its step adapter completes into the caller's
 * actual home, or into a temporary owned frame whose payload is the discarded
 * value and whose slots are its owners. */
static void c_callable_class_ready_thunk(LirC *c, uint32_t function, XrLirCallableType signature) {
    uint32_t result_type = c_callable_result_type(c, signature);
    const XrtValuePlanSpec *spec = c_value_type_spec(c, result_type);
    c_format(c, "static XrtTaskStep xrl_step_thunk_%u(uintptr_t context", function);
    c_callable_parameters(c, signature, true);
    c_text(c, ", XrlDirectStepResult *out, XrlDirectStepResult ***pending) {\n"
        "    (void)pending;\n"
        "    XrtManagedRoot *root = NULL; XrtManagedFrame *discard = NULL;\n");
    c_format(c, "    XrlLandingValue_%u landing;\n", result_type);
    c_text(c, "    if (out->landing) {\n"
        "        const XrtInlineValueHome *home = out->landing->home;\n");
    c_format(c, "        landing = (XrlLandingValue_%u){home->frame, home->first_owner, home->value};\n", result_type);
    c_text(c, "    } else {\n"
        "        if (!out->discard) { (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, 0);\n"
        "            return (XrtTaskStep){.failed=true}; }\n"
        "        static const size_t owned[] = {");
    for (size_t i = 0; i < spec->owned_count && c_request_poll(c); ++i) {
        if (i) c_text(c, ", ");
        c_format(c, "%zu", spec->owned_offsets[i]);
    }
    c_format(c, "};\n        static const XrtManagedFrameSpec spec = {.slot_count=%zu, .payload_size=%zu, "
        ".payload_alignment=%zu, .owned_offsets=owned};\n", spec->owned_count, spec->size, spec->alignment);
    c_text(c, "        void *payload = NULL;\n"
        "        root = xrt_native_managed_root(0);\n"
        "        if (!root) return (XrtTaskStep){.failed=true};\n"
        "        XrtManagedStatus status = xrt_managed_frame_enter_payload(root, &spec, &discard, &payload);\n"
        "        if (status != XRT_MANAGED_OK) { (void)xrt_fail_managed(xrt_exec_current(), status, 0);\n"
        "            return (XrtTaskStep){.failed=true}; }\n");
    c_format(c, "        landing = (XrlLandingValue_%u){discard, 0, payload};\n"
        "    }\n    xrl_thunk_%u(context, landing, a0);\n", result_type, function);
    c_text(c, "    if (discard && xrt_managed_frame_leave(root, discard) != XRT_MANAGED_OK) abort();\n"
        "    if (xrt_exec_current()->status != XRT_STATUS_OK) return (XrtTaskStep){.failed=true};\n"
        "    out->ready = true;\n    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE}};\n}\n");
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
        for (uint32_t t = 0; c->step_callables && t < c->constructed_count; ++t) {
            if (c->constructed_types[t].step_callable &&
                xr_lir_callable_accepts(c->request->module, XR_LIR_TYPE_COUNT + t, closure.callable)) {
                step_type = XR_LIR_TYPE_COUNT + t;
                break;
            }
        }
        if (c_task_step(c, function.id)) {
            const XrLirFunctionData *f=&c->request->module->functions[function.id - 1];
            if (c_class_callback_target(c, function.id)) c_callable_class_step_thunk(c, function, closure, signature);
            else if (c_string_step_signature(signature)) {
                c_format(c, "static XrtTaskStep xrl_step_thunk_%" PRIu32 "(uintptr_t context, XrtManagedHeader *arg) {\n"
                    "    (void)context;\n    return xrl_step_body%" PRIu32 "(NULL, (XrtTaskResult){0}, "
                    "(const XrtTaskArgument[]){{.kind=XRT_TASK_ARGUMENT_STRING,.as.managed=arg}}",
                    function.id, function.id);
                if (closure.state_capture) c_text(c, ", (XrtModuleState *)context");
                c_text(c, ");\n}\n");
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
            else if (closure.state_capture && p + 1 == target.parameter_count) {
                if (closure.capture_count) c_format(c, "env->c%" PRIu32, closure.capture_count);
                else c_text(c, "(XrtModuleState *)context");
            }
            else c_format(c,"a%" PRIu32,p-closure.capture_count);
        }
        if (signature.throws) {
            if (owned || target.parameter_count) c_text(c, ", ");
            if (!owned && signature.result != XR_LIR_UNIT) c_text(c, "success, ");
            c_text(c, "error");
        }
        c_text(c, void_result ? ");\n    return;\n}\n" : ");\n}\n");
        if (c_string_step_signature(signature)) step_type = 0;
        if (step_type && xr_lir_class_callback_signature(c->request->module, &signature))
            c_callable_class_ready_thunk(c, function.id, signature);
        else if (step_type) {
            c_format(c, "static XrlStepValue xrl_step_thunk_%" PRIu32 "(uintptr_t context", function.id);
            c_callable_parameters(c, signature, true); c_text(c, ", XrlColdStep *cold) {\n    (void)cold;\n    ");
            if (signature.result == XR_LIR_U64) c_text(c, "return XRL_STEP_READY(xrt_task_scalar_from_u64(");
            else if (signature.result != XR_LIR_UNIT) c_text(c, "return XRL_STEP_READY((int64_t)");
            c_format(c, "xrl_thunk_%" PRIu32 "(context", function.id);
            for (uint32_t p = 0; p < signature.parameter_count; ++p) c_format(c,", a%" PRIu32,p);
            c_text(c, signature.result == XR_LIR_U64 ? ")));\n" : signature.result == XR_LIR_UNIT ? ");\n" : "));\n");
            if (signature.result == XR_LIR_UNIT) c_text(c, "    return XRL_STEP_READY(0);\n");
            c_text(c, "}\n");
        }
        /* The status entry calls the body's status signature; a body
         * without one cannot fail and is called through its thunk. */
        XrLirType status_type = 0;
        for (uint32_t t = 0; c->status_callables && t < c->constructed_count; ++t)
            if (c->constructed_types[t].status_callable &&
                xr_lir_callable_accepts(c->request->module, XR_LIR_TYPE_COUNT + t, closure.callable)) {
                status_type = XR_LIR_TYPE_COUNT + t;
                break;
            }
        if (status_type) {
            const XrLirFunctionData *body = &c->request->module->functions[function.id - 1];
            bool status = owned ? c_values_status(c, function.id) : c_status_signature(c, function.id);
            if (!status && (body->kind != XR_LIR_FUNCTION_DEFINITION || body->may_fail)) {
                c_error(c, XR_LIR_C_UNSUPPORTED, "function value status entry for a body without a status signature");
                return;
            }
            c_format(c, "static %s xrl_status_thunk_%" PRIu32 "(XrtExec *exec, uintptr_t context",
                owned ? "void" : c_type(c, signature.result), function.id);
            if (owned) c_format(c, ", XrlLandingValue_%" PRIu32 " landing", c_callable_result_type(c, signature));
            c_callable_parameters(c, signature, true);
            c_text(c, ") {\n    (void)context; (void)exec;\n");
            if (!status) {
                c_format(c, "    %sxrl_thunk_%" PRIu32 "(context", void_result ? "" : "return ",
                    function.id);
                if (owned) c_text(c, ", landing");
                for (uint32_t p = 0; p < signature.parameter_count; ++p) c_format(c, ", a%" PRIu32, p);
                if (xr_lir_callable_invocation_source(&signature)) c_text(c, ", invocation_source");
                c_text(c, ");\n}\n");
            } else {
                if (xr_lir_callable_invocation_source(&signature)) c_text(c, "    (void)invocation_source;\n");
                if (closure.capture_count)
                    c_format(c, "    const XrlFnEnv_%" PRIu32 " *env = (const void *)context;\n", function.id);
                c_format(c, "    %sxrl_f%" PRIu32 "_s(exec", void_result ? "" : "return ",
                    function.id);
                if (owned) c_text(c, ", landing");
                for (uint32_t p = 0; p < target.parameter_count; ++p) {
                    c_text(c, ", ");
                    if (p < closure.capture_count) {
                        if (c_indirect_parameter(c, target.parameter_types[p])) c_text(c, "&");
                        c_format(c, "env->c%" PRIu32, p);
                    } else if (closure.state_capture && p + 1 == target.parameter_count) {
                        if (closure.capture_count) c_format(c, "env->c%" PRIu32, closure.capture_count);
                        else c_text(c, "(XrtModuleState *)context");
                    } else c_format(c, "a%" PRIu32, p - closure.capture_count);
                }
                c_text(c, ");\n}\n");
            }
        }
        c_format(c,"static const XrlFnEntry xrl_entry_%" PRIu32 " = {.s%" PRIu32 "=xrl_thunk_%" PRIu32,
            function.id,closure.callable,function.id);
        if (step_type) c_format(c,", .k%" PRIu32 "=xrl_step_thunk_%" PRIu32, step_type, function.id);
        if (status_type) c_format(c,", .r%" PRIu32 "=xrl_status_thunk_%" PRIu32, status_type, function.id);
        c_text(c,"};\n");
    }
}
static void c_callable_declarations(LirC *c) {
    for (uint32_t b = 0; b < c->view.block_count && c_request_poll(c); ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->request->module,c->function,b,&block); xr_lir_block_view(c->request->module,block,&view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v; xr_lir_instruction_view(c->request->module,block,n,&v);
            if (v.op == XR_LIR_CELL_NEW && v.type == XR_LIR_I64_CELL)
                c_format(c,"    int64_t xrl_cell_%" PRIu32 ";\n",v.result);
            if (v.op == XR_LIR_FUNCTION_REF && v.operand_count && !c_callable_state_context(c, &v))
                c_format(c,"    XrlFnEnv_%" PRIu32 " xrl_env_%" PRIu32 ";\n",v.callee,v.result);
        }
    }
}
static bool c_exec_form(LirC *c, uint32_t id);
static void c_callable_entry(LirC *c, uint32_t value, bool step) {
    /* A call with a failure edge takes the value's status entry. */
    bool status = !step && c_failure_status(c);
    c_text(c,"((const XrlFnEntry *)"); c_value(c,value);
    c_format(c,".entry)->%c%" PRIu32 "(",step ? 'k' : status ? 'r' : 's',c_value_type(c,value));
    if (status) c_format(c, "%s, ", c_exec_form(c, c->function.id) ? "xrl_exec" : "xrt_exec_current()");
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
        if (signature.parameters[p - 1].type == XR_LIR_I64_REF)
            c_call_argument(c, XR_LIR_I64_REF, v->operands[p]);
        else {
            if (c_indirect_parameter(c, c_value_type(c, v->operands[p]))) c_text(c, "&");
            c_value(c, v->operands[p]);
        }
    }
    if (xr_lir_callable_invocation_source(&signature))
        c_format(c, ", UINT32_C(%" PRIu32 ")", source);
    if (step && !c_string_step_signature(signature)) c_text(c, xr_lir_class_callback_signature(c->request->module, &signature) ?
        ", &xrl_immediate, &xrl_pending" : ", &cold");
}
/* Both native callable entries use the same checked lexical release. */
static void c_guarded_unit_release(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    XrLirInstructionView cleanup;
    if (!xr_lir_class_guard_cleanup(c->request->module, v->callee, v->result != 0, &cleanup)) {
        c_error(c, XR_LIR_C_INVALID_LIR, "guarded callback lost its registered release");
        return;
    }
    const XrLirValueHome *receiver = &c->homes->values[v->operands[1]];
    c_text(c, ", &(XrtNativeClassField){");
    c_value(c, v->operands[1]);
    c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")}, "
        "UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")", receiver->type,
        (uint32_t)cleanup.bits, (uint32_t)(cleanup.bits >> 32), source);
    if (v->result) c_text(c, cleanup.op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? ", true" : ", false");
}

static void c_state_begin(LirC *, uint32_t);
static void c_state_uninitialized(LirC *, uint32_t);
static void c_state_end(LirC *);
static void c_callable_instruction(LirC *c, const XrLirInstructionView *v, uint32_t source) {
    if (c_i64_ref_point(c,v)) {
        uint32_t reference = v->operands[0];
        c_state_begin(c, c_failure_status(c));
        c_text(c,"    { XrlI64Ref ref = "); c_value(c,reference); c_text(c,";\n");
        c_text(c,"    if (ref.module && !xrt_module_reference_ready(ref.module))\n");
        c_state_uninitialized(c, source);
        c_state_end(c);
        if (v->op == XR_LIR_CELL_READ) c_format(c,"    v%" PRIu32 " = *ref.address;\n",v->result);
        else {
            c_text(c,"    *ref.address = "); c_value(c,v->operands[1]); c_text(c,";\n");
        }
        c_text(c,"    }\n");
        return;
    }
    if (v->op == XR_LIR_FUNCTION_REF) {
        const XrLirHomeEvent *event = c_callable_event(c,v->result);
        if (!event) return;
        const bool state_context = c_callable_state_context(c, v);
        for (uint32_t p = 0; !state_context && p < v->operand_count; ++p) {
            c_format(c,"    xrl_env_%" PRIu32 ".c%" PRIu32 " = ",v->result,p);
            c_value(c,v->operands[p]); c_text(c,";\n");
        }
        if (event->callable_transport == XR_LIR_CALLABLE_TRANSPORT_OWNED) {
            c_callable_owned_constructor(c,v,source); return;
        }
        c_format(c,"    v%" PRIu32 " = (XrtFunction){&xrl_entry_%" PRIu32 ", ",v->result,v->callee);
        if (state_context) {
            c_text(c, "(uintptr_t)");
            c_value(c, v->operands[0]);
        } else if (v->operand_count) c_format(c, "(uintptr_t)&xrl_env_%" PRIu32, v->result);
        else c_text(c, "0");
        c_text(c,", NULL};\n");
    } else if (v->op == XR_LIR_PROTECTED_I64_CALL || v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE) {
        c->leave_edge = c_failure_status(c);
        if (v->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE) {
            XrLirInstructionView release;
            if (!xr_lir_class_guard_cleanup(c->request->module, v->callee, false, &release)) {
                c_error(c, XR_LIR_C_INVALID_LIR, "protected edit lost its active writer release");
                return;
            }
            c_format(c, "    v%" PRIu32 " = xrt_native_guarded_slot_write(&(XrtNativeClassField){", v->result);
            c_value(c, v->operands[1]);
            c_format(c, ", &xrl_value_image, UINT32_C(%" PRIu32 "), UINT32_C(%" PRIu32 ")}, UINT32_C(%" PRIu32
                "), UINT32_C(%" PRIu32 ")", c->homes->values[v->operands[1]].type, (uint32_t)v->bits,
                (uint32_t)release.bits, (uint32_t)(release.bits >> 32));
        } else {
            c_format(c, "    v%" PRIu32 " = xrt_native_protected_i64_call(", v->result);
            c_value(c, v->operands[1]);
        }
        c_text(c, ", ((const XrlFnEntry *)");
        c_value(c, v->operands[0]);
        c_format(c, ".entry)->s%" PRIu32 ", ", c_value_type(c, v->operands[0]));
        c_value(c, v->operands[0]);
        c_format(c, ".environment, UINT32_C(%" PRIu32 "))%s;\n", source, v->type == XR_LIR_I1 ? " != 0" : "");
        c_status_leave(c, "    ");
    } else if (xr_lir_guarded_call(v->op)) {
        /* A failure leaves on the call's failure edge, if it has one. */
        c->leave_edge = c_failure_status(c);
        if (v->type == XR_LIR_I1)
            c_format(c, "    v%" PRIu32 " = 0 != xrt_native_guarded_i64_call(xrl_predicate_word, "
                "(uintptr_t)&(XrlPredicate){((const XrlFnEntry *)", v->result);
        else if (v->result) c_format(c, "    v%" PRIu32 " = xrt_native_guarded_i64_call(((const XrlFnEntry *)", v->result);
        else c_text(c, "    if (xrt_native_guarded_unit_call(((const XrlFnEntry *)");
        c_value(c, v->operands[0]);
        c_format(c, ".entry)->s%" PRIu32 ", ", c_value_type(c, v->operands[0]));
        c_value(c, v->operands[0]);
        c_text(c, v->type == XR_LIR_I1 ? ".environment}" : ".environment");
        if (v->result) { c_text(c, ", "); c_value(c, v->operands[2]); }
        c_guarded_unit_release(c, v, source);
        if (v->result) {
            /* The value call records a failure in the execution context. */
            c_text(c, ");\n");
            c_status_leave(c, "    ");
        } else {
            c_text(c, ")) {\n");
            c_leave_pending(c, "        ");
            c_text(c, "    }\n");
        }
    } else if (v->op == XR_LIR_CALL_INDIRECT) {
        bool owned = v->result && c_values_owned_type(c,v->type);
        if (owned) c_values_ensure(c,source);
        c_text(c,"    "); if (v->result && !owned) { c_value(c,v->result); c_text(c," = "); }
        c_callable_invocation(c,v,source,false);
        c_text(c,");\n");
        if (c->runtime && !c_failure_status(c)) c_status_leave(c, "    ");
    } else if (v->op == XR_LIR_FUNCTION_SCOPE_ENTER)
        c_format(c,"    v%" PRIu32 " = UINT32_C(%" PRIu32 ");\n",v->result,v->result);
    else if (v->op == XR_LIR_FUNCTION_WEAKEN || v->op == XR_LIR_FUNCTION_BIND ||
        (v->op == XR_LIR_FUNCTION_SCOPE_LEAVE && v->result)) {
        const XrLirHomeEvent *event = c_callable_event(c,v->result);
        if (!event) return;
        uint32_t value = v->operands[v->operand_count-1];
        if (v->op == XR_LIR_FUNCTION_BIND && event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY) {
            uint32_t status = c_failure_status(c);
            if (status) c_format(c, "    v%" PRIu32 " = 0;\n", status);
        }
        if (event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_COPY) {
            c_values_replace_begin(c,v->result,source); c_text(c,"&"); c_value(c,value); c_values_replace_end(c,source);
        } else if (event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE) {
            c_values_ensure(c,source); c_text(c,"    {\n"); c_callable_move(c,v->result,value,source); c_text(c,"    }\n");
        } else if (event->transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_BORROW) {
            c_text(c,"    "); c_value(c,v->result); c_text(c," = "); c_value(c,value); c_text(c,";\n");
        } else c_error(c,XR_LIR_C_INVALID_LIR,"callable alias has no final transfer mode");
    } else if (v->op == XR_LIR_CELL_NEW) {
        bool may_repeat=true;
        XrLirBlock block={c->request->module,c->function.id,c->block};
        if (v->type!=XR_LIR_I64_CELL ||
            xr_lir_block_may_repeat(c->request->module,block,&may_repeat)!=XR_LIR_OK || may_repeat) {
            c_error(c,XR_LIR_C_INVALID_LIR,"Frame scalar Cell lacks completed one-shot construction facts");return;
        }
        c_format(c,"    xrl_cell_%" PRIu32 " = ",v->result); c_value(c,v->operands[0]);
        c_format(c,";\n    v%" PRIu32 " = &xrl_cell_%" PRIu32 ";\n",v->result,v->result);
    } else if (v->op == XR_LIR_CELL_READ) {
        c_format(c,"    v%" PRIu32 " = *",v->result); c_value(c,v->operands[0]); c_text(c,";\n");
    } else if (v->op == XR_LIR_CELL_WRITE) {
        c_text(c,"    *"); c_value(c,v->operands[0]); c_text(c," = "); c_value(c,v->operands[1]); c_text(c,";\n");
    }
    if (v->op == XR_LIR_FUNCTION_SCOPE_LEAVE) {
        c_callable_scope_release(c);
        c_cell_scope_release(c);
    }
}
