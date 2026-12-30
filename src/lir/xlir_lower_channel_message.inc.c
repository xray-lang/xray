/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_channel_message.inc.c - Messages that go through a channel in an Array
 *
 * KEY CONCEPT:
 *   A channel transports one word or one reference per message. A message that
 *   is neither, such as a struct or a nullable number, goes through it as the
 *   only row of an Array. A send makes that Array. What an operation answers
 *   has such Arrays as well, and a helper makes the declared answer of it.
 */

/* The message of ENDPOINT if it goes through the channel in an Array. */
static XrXirType lower_channel_boxed(const Lower *c, XrXirType endpoint) {
    const XrXirType message = xr_xir_channel_element(c->source->types, endpoint);
    return lower_message_boxes(c, lower_type(c, message)) ? message : XR_XIR_UNIT;
}

static bool lower_channel_drop(Lower *c, XrLirBlock block, XrLirValue value, XrLirSource source) {
    const XrLirType type = c->module->functions[block.function - 1].values[value.id - 1].type;
    if (!lower_managed_type(c, type)) return true;
    XrLirInstruction drop = {.op=lower_drop_operation(type),.type=XR_LIR_UNIT,.operands=&value,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
}

/* A value of its own for the borrowed VALUE. */
static bool lower_channel_keep(Lower *c, XrLirBlock block, XrLirSource source, XrLirValue *value) {
    const XrLirType type = c->module->functions[block.function - 1].values[value->id - 1].type;
    if (!lower_managed_type(c, type)) return true;
    XrLirValue borrowed = *value;
    XrLirInstruction retain = {.op=lower_retain_operation(type),.type=type,.operands=&borrowed,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_value(c->module, block, &retain, value));
}

/* Reads the message in field AT of the answer SUM. BOXED is its type if the
 * field holds an Array of it. */
static bool lower_channel_message(Lower *c, XrLirBlock block, XrLirValue sum, const XrLirRecordField *field, uint64_t at,
    XrLirType boxed, XrLirSource source, XrLirValue *message) {
    XrLirInstruction get = {.op=XR_LIR_SUM_GET,.type=field->type,.bits=at,.operands=&sum,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_emit_value(c->module, block, &get, message)) &&
        lower_channel_keep(c, block, source, message) &&
        (!boxed || lower_task_unwrap(c, block, boxed, source, message));
}

/* Ends BLOCK with a test and goes on in *NEXT if the tag is not VARIANT. */
static bool lower_channel_case(Lower *c, XrLirBlock block, XrLirValue tag, uint32_t variant, XrLirSource source,
    XrLirBlock *found, XrLirBlock *next) {
    const XrLirFunction function = {c->module, block.function};
    XrLirValue pair[2] = {tag, {0}}, same = {0};
    XrLirInstruction ordinal = {.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=variant,.source=source};
    XrLirInstruction test = {.op=XR_LIR_ICMP,.type=XR_LIR_I1,.predicate=XR_LIR_EQ,.operands=pair,.operand_count=2,.source=source};
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&same,.operand_count=1,.edge_count=2,.source=source};
    if (!lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, found)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, next)) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &ordinal, &pair[1])) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &test, &same))) return false;
    branch.edges[0].target = *found;
    branch.edges[1].target = *next;
    return lower_build(c, xr_lir_set_terminator(c->module, block, &branch));
}

static bool lower_channel_helper(Lower *c, const char *role, const XrLirType *parameters, uint32_t count, XrLirType result,
    XrLirType array_result, XrLirFunction *function, XrLirBlock *entry, XrLirValue *formals) {
    char name[64];
    const int length = snprintf(name, sizeof(name), "channel_%s_%u", role, c->module->function_count);
    /* A function among the arguments may be what the helper gives back. */
    XrLirFunctionCallableParameter kept = {0};
    XrLirCallableType signature;
    for (uint32_t p = 0; p < count; ++p)
        if (xr_lir_callable_type_view(c->module, parameters[p], &signature) == XR_LIR_OK)
            kept = (XrLirFunctionCallableParameter){p, {.type=parameters[p],.mode=XR_PARAM_READ,.escaping=true}};
    const XrLirFunctionSpec spec = {.name=name,.name_length=(size_t)length,.parameters=parameters,.parameter_count=count,
        .callable_parameters=kept.contract.escaping ? &kept : NULL,.callable_parameter_count=kept.contract.escaping,
        .result=result,.kind=XR_LIR_FUNCTION_DEFINITION};
    const XrLirArrayShape shape = {array_result};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, function)) ||
        !lower_build(c, xr_lir_internal_slice_helper_add(c->module, function->id)) ||
        (array_result && !lower_build(c, xr_lir_set_array_result(c->module, *function, &shape))) ||
        !lower_build(c, xr_lir_define_function(c->module, *function)) ||
        !lower_build(c, xr_lir_add_block(c->module, *function, NULL, 0, entry)) ||
        !lower_build(c, xr_lir_set_entry(c->module, *function, *entry))) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, *function, p, &formals[p])) ||
            (parameters[p] == XR_LIR_ARRAY && !lower_build(c, xr_lir_set_array_shape(c->module, formals[p], &shape)))) return false;
    return true;
}
static bool lower_channel_return(Lower *c, XrLirBlock block, XrLirValue value, XrLirSource source) {
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1,.source=source};
    return lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

/* The helper makes the answer TO of the answer FROM, whose messages have the
 * type BOXED and are in Arrays. */
static bool lower_channel_answer_define(Lower *c, XrLirType from, XrLirType to, XrLirType boxed, XrLirFunction *function) {
    const XrLirSource source = lower_source(c);
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    XrLirBlock block = {0};
    XrLirValue answer = {0}, tag = {0};
    XrLirInstruction read = {.op=XR_LIR_SUM_TAG,.type=XR_LIR_I64,.operands=&answer,.operand_count=1,.source=source};
    if (!lower_channel_helper(c, "answer", &from, 1, to, XR_LIR_TYPE_INVALID, function, &block, &answer) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &read, &tag))) return false;
    XR_CHECK(xr_lir_sum_variants(c->module, from, &fields, &field_count, &variants, &variant_count), "an answer is a sum");
    for (uint32_t v = 0; v < variant_count; ++v) {
        XrLirBlock found = block, next = {0};
        const XrLirSumVariant variant = variants[v];
        XrLirValue message = {0}, made = {0};
        XrLirInstruction construct = {.op=XR_LIR_SUM_NEW,.type=to,.bits=v,.operands=variant.field_count ? &message : NULL,
            .operand_count=variant.field_count,.source=source};
        if ((v + 1 < variant_count && !lower_channel_case(c, block, tag, v, source, &found, &next)) ||
            (variant.field_count && !lower_channel_message(c, found, answer, &fields[variant.field_begin], variant.field_begin,
                boxed, source, &message)) ||
            !lower_build(c, xr_lir_emit_value(c->module, found, &construct, &made)) ||
            !lower_channel_return(c, found, made, source)) return false;
        block = next;
    }
    return true;
}

/* The helper reads the message out of the answer FROM of a receive, or gives
 * back a value of its own of the second argument. */
static bool lower_channel_default_define(Lower *c, XrXirType message, XrLirType from, XrLirFunction *function) {
    const XrLirSource source = lower_source(c);
    const XrLirType result = lower_type(c, message), parameters[2] = {from, result};
    const XrLirType element = result == XR_LIR_ARRAY ? lower_array_element(c, message) : XR_LIR_TYPE_INVALID;
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    XrLirBlock block = {0}, found = {0}, next = {0};
    XrLirValue formals[2] = {{0}}, tag = {0}, value = {0};
    XrLirInstruction read = {.op=XR_LIR_SUM_TAG,.type=XR_LIR_I64,.operands=&formals[0],.operand_count=1,.source=source};
    return lower_channel_helper(c, "default", parameters, 2, result, element, function, &block, formals) &&
        lower_build(c, xr_lir_emit_value(c->module, block, &read, &tag)) &&
        lower_channel_case(c, block, tag, 0, source, &found, &next) &&
        xr_lir_sum_variants(c->module, from, &fields, &field_count, &variants, &variant_count) &&
        lower_channel_message(c, found, formals[0], fields, 0, lower_message_boxes(c, result) ? result : XR_LIR_TYPE_INVALID,
            source, &value) &&
        lower_channel_return(c, found, value, source) && lower_channel_keep(c, next, source, &formals[1]) &&
        lower_channel_return(c, next, formals[1], source);
}

/* The helper makes a nullable TO of the nullable Array FROM that holds it. */
static bool lower_channel_arm_define(Lower *c, XrLirType from, XrLirType to, XrLirType boxed, XrLirFunction *function) {
    const XrLirSource source = lower_source(c);
    XrLirBlock block = {0}, some = {0}, none = {0};
    XrLirValue formal = {0}, present = {0}, message = {0}, made = {0}, absent = {0};
    XrLirInstruction test = {.op=XR_LIR_NULLABLE_IS_SOME,.type=XR_LIR_I1,.operands=&formal,.operand_count=1,.source=source};
    XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP,.type=XR_LIR_ARRAY,.bits=XR_LIR_UNWRAP_PRESENT,.operands=&formal,
        .operand_count=1,.source=source};
    XrLirInstruction wrap = {.op=XR_LIR_NULLABLE_SOME,.type=to,.operands=&message,.operand_count=1,.source=source};
    XrLirInstruction empty = {.op=XR_LIR_NULLABLE_NONE,.type=to,.source=source};
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&present,.operand_count=1,.edge_count=2,.source=source};
    if (!lower_channel_helper(c, "arm", &from, 1, to, XR_LIR_TYPE_INVALID, function, &block, &formal) ||
        !lower_build(c, xr_lir_add_block(c->module, *function, NULL, 0, &some)) ||
        !lower_build(c, xr_lir_add_block(c->module, *function, NULL, 0, &none)) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &test, &present))) return false;
    branch.edges[0].target = some;
    branch.edges[1].target = none;
    return lower_build(c, xr_lir_set_terminator(c->module, block, &branch)) &&
        lower_build(c, xr_lir_emit_value(c->module, some, &unwrap, &message)) &&
        lower_task_unwrap(c, some, boxed, source, &message) &&
        lower_build(c, xr_lir_emit_value(c->module, some, &wrap, &made)) &&
        lower_channel_drop(c, some, message, source) && lower_channel_return(c, some, made, source) &&
        lower_build(c, xr_lir_emit_value(c->module, none, &empty, &absent)) && lower_channel_return(c, none, absent, source);
}

/* What stands in the module for the answer or the endpoint TYPE. */
static LowerChannelAnswer *lower_channel_answer(Lower *c, XrXirType type) {
    if (!c->channel_answers) c->channel_answers = lower_alloc(c, c->source->types->count, sizeof(*c->channel_answers));
    return c->channel_answers ? &c->channel_answers[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE] : NULL;
}

/* The sum that an operation declared as ANSWER makes of messages of ENDPOINT. */
static bool lower_channel_sum(Lower *c, uint32_t answer, XrLirType endpoint, bool sending, XrLirType *output) {
    const XrNativeChannelResult result = xr_native_channel_result(answer);
    XrLirRecordField fields[2];
    XrLirSumVariant variants[4];
    XR_CHECK(result.variants <= 4 && result.fields <= 2, "an answer has four variants at most");
    for (uint32_t f = 0; f < result.fields; ++f)
        fields[f] = (XrLirRecordField){.type=xr_lir_channel_element(c->module, endpoint, sending),
            .array_element=xr_lir_channel_array_element(c->module, endpoint)};
    for (uint32_t v = 0, field = 0; v < result.variants; ++v) {
        variants[v] = (XrLirSumVariant){.field_begin=field,.field_count=result.carriers >> v & 1u};
        field += variants[v].field_count;
    }
    return lower_build(c, xr_lir_sum_type(c->module, fields, result.fields, variants, result.variants, output));
}

/* Emits OPERATION of a channel whose answer needs a helper, and makes the
 * declared answer TYPE of what it answers. DEFAULT_VALUE is what a receive
 * gives when the channel is closed. */
static bool lower_channel_converted(LowerFunction *f, uint32_t b, XrLirInstruction *operation, XrXirType endpoint,
    XrXirType type, const XrLirValue *default_value, XrLirValue *result) {
    Lower *c = f->owner;
    const bool sending = xr_lir_channel_send(operation->op);
    const XrXirType message = xr_xir_channel_element(c->source->types, endpoint);
    LowerChannelAnswer *answer = lower_channel_answer(c, default_value ? endpoint : type);
    if (!answer) return false;
    if (!answer->carried) {
        const uint32_t declared = !sending ? XR_NATIVE_DECLARATION_RECV : operation->op == XR_LIR_CHANNEL_SEND ?
            XR_NATIVE_DECLARATION_SEND_RESULT : XR_NATIVE_DECLARATION_TRY_SEND_RESULT;
        XrLirType carried = XR_LIR_TYPE_INVALID;
        XrLirFunction helper = {0};
        if (!lower_channel_sum(c, declared, lower_type(c, endpoint), sending, &carried) ||
            !(default_value ? lower_channel_default_define(c, message, carried, &helper) :
                lower_channel_answer_define(c, carried, lower_type(c, type), lower_type(c, message), &helper))) return false;
        *answer = (LowerChannelAnswer){carried, helper};
    }
    XrLirValue values[2] = {{0}, default_value ? *default_value : (XrLirValue){0}};
    operation->type = answer->carried;
    XrLirInstruction call = {.op=XR_LIR_CALL,.type=lower_type(c, type),.callee=answer->helper,.operands=values,
        .operand_count=default_value ? 2u : 1u,.source=operation->source};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], operation, &values[0])) &&
        lower_fail_runtime_forward(f, b, values, call.operand_count) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, result)) &&
        lower_channel_drop(c, f->blocks[b], values[0], operation->source);
}

/* The arm VALUE that sends a boxed MESSAGE names the same end and the Array. */
static bool lower_channel_send_arm(LowerFunction *f, uint32_t b, XrXirType message, XrLirType endpoint, XrLirValue *value) {
    Lower *c = f->owner;
    const XrLirSource source = lower_source(c);
    const XrLirType row = lower_array_row(c, message);
    const XrLirRecordField fields[2] = {{.type=endpoint},{.type=XR_LIR_ARRAY,.array_element=row}};
    XrLirType pair = XR_LIR_TYPE_INVALID;
    XrLirValue parts[2] = {{0}};
    XrLirInstruction read = {.op=XR_LIR_RECORD_FIELD,.type=endpoint,.operands=value,.operand_count=1,.source=source};
    XrLirInstruction make = {.op=XR_LIR_RECORD_NEW,.operands=parts,.operand_count=2,.source=source};
    if (!lower_build(c, xr_lir_tuple_type(c->module, fields, 2, &pair)) ||
        !lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &parts[0]))) return false;
    read.type = lower_type(c, message);
    read.bits = 1;
    make.type = pair;
    XrLirValue made = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &parts[1])) ||
        !lower_task_wrap(c, f->blocks[b], row, source, true, &parts[1]) ||
        !lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &make, &made)) ||
        !lower_channel_drop(c, f->blocks[b], parts[1], source) ||
        !lower_channel_drop(c, f->blocks[b], parts[0], source)) return false;
    *value = made;
    return true;
}

/* The channel end that an arm of the type ARM uses, and whether it sends. */
static XrXirType lower_select_endpoint(const Lower *c, XrXirType arm, bool *sends) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, arm);
    const bool tuple = node && node->kind == XR_XIR_TYPE_TUPLE && node->parameter_count;
    *sends = tuple && node->parameter_count == 2;
    return tuple ? node->parameters[0].type : arm;
}

/* Makes the declared tuple of the winner and of what each arm received. */
static bool lower_select_answer(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t arms,
    XrLirValue carried, XrLirValue *result) {
    Lower *c = f->owner;
    const XrLirSource source = lower_source(c);
    const XrLirType declared = lower_type(c, op->type);
    XrLirValue *parts = lower_alloc(c, (size_t)arms + 1, sizeof(*parts));
    bool good = parts != NULL;
    for (uint32_t n = 0; good && n <= arms; ++n) {
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        const XrLirType from = c->module->functions[f->function.id - 1].values[carried.id - 1].type;
        good = lower_build(c, xr_lir_aggregate_fields(c->module, from, &fields, &count));
        XrLirInstruction read = {.op=XR_LIR_RECORD_FIELD,.type=good ? fields[n].type : XR_LIR_TYPE_INVALID,.bits=n,
            .operands=&carried,.operand_count=1,.source=source};
        good = good && lower_build(c, xr_lir_aggregate_fields(c->module, declared, &fields, &count));
        const XrLirType to = good ? fields[n].type : XR_LIR_TYPE_INVALID;
        bool sends = false;
        const XrXirType arm = n ? xr_xir_operand_type(f->source, f->source->operands[op->args[0] + n - 1]) : XR_XIR_UNIT;
        const XrXirType message = n ? lower_channel_boxed(c, lower_select_endpoint(c, arm, &sends)) : XR_XIR_UNIT;
        if (message == XR_XIR_UNIT) {
            good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &parts[n]));
            continue;
        }
        if (!xr_xir_type_is_receiver(c->source->types, arm)) {
            XrLirInstruction empty = {.op=XR_LIR_NULLABLE_NONE,.type=to,.source=source};
            good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &empty, &parts[n]));
            continue;
        }
        LowerChannelAnswer *answer = lower_channel_answer(c, xr_xir_type_node(c->source->types, op->type)->parameters[n].type);
        good = good && answer;
        if (good && !answer->carried) {
            XrLirFunction helper = {0};
            good = lower_channel_arm_define(c, read.type, to, lower_type(c, message), &helper);
            if (good) *answer = (LowerChannelAnswer){read.type, helper};
        }
        XrLirValue received = {0};
        XrLirInstruction call = {.op=XR_LIR_CALL,.type=to,.operands=&received,.operand_count=1,.source=source};
        if (good) call.callee = answer->helper;
        good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &received)) &&
            lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, &parts[n])) &&
            lower_channel_drop(c, f->blocks[b], received, source);
    }
    XrLirInstruction make = {.op=XR_LIR_RECORD_NEW,.type=declared,.operands=parts,.operand_count=arms + 1,.source=source};
    good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &make, result));
    for (uint32_t n = arms + 1; good && n-- > 0;) good = lower_channel_drop(c, f->blocks[b], parts[n], source);
    xr_free(parts);
    return good;
}

static bool lower_channel_select(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    const uint32_t count = op->args[1], arms = count - (op->immediate == XR_LIR_SELECT_AFTER);
    const XrLirRecordField *declared = NULL;
    uint32_t declared_count = 0;
    /* The Arrays that travel, and after them the answer. */
    XrLirValue *args = lower_alloc(c, count, sizeof(*args)), *owners = lower_alloc(c, (size_t)arms + 1, sizeof(*owners));
    XrLirRecordField *fields = lower_alloc(c, (size_t)arms + 1, sizeof(*fields));
    bool good = args && owners && fields && lower_receive_type(c, op->type) &&
        lower_build(c, xr_lir_aggregate_fields(c->module, lower_type(c, op->type), &declared, &declared_count));
    if (good) XR_CHECK(declared_count == arms + 1, "a select answers its winner and one value for each arm");
    for (uint32_t n = 0; good && n <= arms; ++n) fields[n] = declared[n];
    bool boxed = false;
    uint32_t owned = 0;
    for (uint32_t a = 0; good && a < count; ++a) {
        const uint32_t id = f->source->operands[op->args[0] + a];
        good = lower_value(f, id, &args[a]);
        if (!good || a >= arms) continue;
        bool sends = false;
        const XrXirType end = lower_select_endpoint(c, xr_xir_operand_type(f->source, id), &sends);
        const XrXirType message = lower_channel_boxed(c, end);
        if (message != XR_XIR_UNIT) {
            boxed = true;
            fields[a + 1] = (XrLirRecordField){0};
            good = lower_build(c, xr_lir_nullable_array_type(c->module, lower_array_row(c, message), &fields[a + 1].type)) &&
                (!sends || lower_channel_send_arm(f, b, message, lower_type(c, end), &args[a]));
            if (good && sends) owners[owned++] = args[a];
        }
    }
    XrLirInstruction select = {.op=XR_LIR_CHANNEL_SELECT,.type=lower_type(c, op->type),.operands=args,.operand_count=count,
        .bits=(uint64_t)op->immediate,.source=lower_source(c)};
    if (good && boxed) good = lower_build(c, xr_lir_tuple_type(c->module, fields, arms + 1, &select.type));
    good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &select, boxed ? &owners[owned] : result));
    if (good && boxed) {
        good = lower_fail_runtime_forward(f, b, owners, owned + 1) &&
            lower_select_answer(f, b, op, arms, owners[owned], result);
        for (uint32_t n = owned + 1; good && n-- > 0;) good = lower_channel_drop(c, f->blocks[b], owners[n], select.source);
    }
    xr_free(fields);
    xr_free(owners);
    xr_free(args);
    return good;
}
