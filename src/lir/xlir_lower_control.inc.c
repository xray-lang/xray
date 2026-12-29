/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_control.inc.c - Project Checked suspension onto executable entries
 *
 * KEY CONCEPT:
 *   A call can need a suspension decision even when it lowers to a primitive
 *   without an entry. Reading its control must never select its body.
 */
static bool lower_active(const Lower *c, uint32_t function) {
    return (c->function_flags[function] & LOWER_ACTIVE) != 0;
}

static bool lower_mark(Lower *c, uint32_t function) {
    if (function >= c->source->function_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked callee");
        return false;
    }
    if (!lower_active(c, function)) {
        XR_DCHECK(c->queued < c->source->function_count, "each function is queued once");
        c->function_flags[function] |= LOWER_ACTIVE;
        c->queue[c->queued++] = function;
    }
    return true;
}

/* A missing summary keeps cancellation possible but grants no permission
 * that requires a known suspension contract. */
static uint8_t lower_control(const Lower *c, uint32_t function) {
    uint8_t *flags = &c->function_flags[function];
    if (!(*flags & (LOWER_HAS_CONTROL | LOWER_MAY_SUSPEND))) {
        XrXirFunctionEffects effects;
        if (xr_xir_compile_specialization_control(c->request->closed, function, &effects, NULL) == XR_XIR_OK) {
            *flags |= LOWER_HAS_CONTROL;
            if (effects.suspend != XR_XIR_EFFECT_NONE) *flags |= LOWER_MAY_SUSPEND;
            if (effects.suspend_conditional) *flags |= LOWER_CONDITIONAL;
        } else {
            *flags |= LOWER_MAY_SUSPEND;
        }
    }
    return *flags;
}

static bool lower_may_cancel(const Lower *c, uint32_t function) {
    return (lower_control(c, function) & LOWER_MAY_SUSPEND) != 0;
}

static bool lower_known_wait(const Lower *c, uint32_t function) {
    const uint8_t wait = LOWER_HAS_CONTROL | LOWER_MAY_SUSPEND;
    return (lower_control(c, function) & wait) == wait;
}

/* A helper depends on its callbacks only if every waiting arm does. */
static void lower_merge_control(const Lower *c, uint32_t function, XrLirFunctionSpec *spec) {
    uint8_t control = lower_control(c, function);
    if (!(control & LOWER_MAY_SUSPEND)) return;
    spec->suspend_conditional = (control & LOWER_CONDITIONAL) && (!spec->may_suspend || spec->suspend_conditional);
    spec->may_suspend = true;
}

/* A test deadline can stop an action but does not change its signature. */
static bool lower_automatic_test_deadline(const Lower *c, uint32_t function) {
    return (c->function_flags[function] & LOWER_TEST_DEADLINE) != 0;
}

static bool lower_can_stop(const Lower *c, uint32_t function) {
    return (lower_control(c, function) & (LOWER_MAY_SUSPEND | LOWER_TEST_DEADLINE)) != 0;
}

static bool lower_can_cancel(const LowerFunction *f) {
    return f->source && lower_can_stop(f->owner, (uint32_t)(f->source - f->owner->source->functions));
}
