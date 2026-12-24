/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_param_mode.h - Shared function parameter contract mode.
 */

#ifndef XR_PARAM_MODE_H
#define XR_PARAM_MODE_H

#include <stdbool.h>

typedef enum XrParamMode {
    XR_PARAM_READ = 0, /* call-bound readonly use */
    XR_PARAM_REF = 1,  /* exclusive read/write place loan */
    XR_PARAM_MOVE = 2, /* unique owner transfer */
} XrParamMode;

typedef enum XrCallArgAccess {
    XR_CALL_ARG_PLAIN = 0, /* ordinary expression */
    XR_CALL_ARG_REF = 1,   /* caller-authorized read/write place */
    XR_CALL_ARG_MOVE = 2,  /* caller-authorized owner transfer */
    XR_CALL_ARG_LENT = 3,  /* a place that the called member always writes, so no `ref` is written */
} XrCallArgAccess;

static inline bool xr_param_mode_is_valid(XrParamMode mode) {
    return mode == XR_PARAM_READ || mode == XR_PARAM_REF || mode == XR_PARAM_MOVE;
}

static inline bool xr_param_mode_is_borrow(XrParamMode mode) {
    return mode == XR_PARAM_REF;
}

static inline const char *xr_param_mode_label(XrParamMode mode) {
    switch (mode) {
        case XR_PARAM_READ:
            return "read";
        case XR_PARAM_REF:
            return "ref";
        case XR_PARAM_MOVE:
            return "move";
        default:
            return "invalid";
    }
}

static inline bool xr_call_arg_access_is_valid(XrCallArgAccess access) {
    return access == XR_CALL_ARG_PLAIN || access == XR_CALL_ARG_REF || access == XR_CALL_ARG_MOVE;
}

/* Whether the call can write the place that the argument names. */
static inline bool xr_call_arg_access_lends(XrCallArgAccess access) {
    return access == XR_CALL_ARG_REF || access == XR_CALL_ARG_LENT;
}

static inline const char *xr_call_arg_access_label(XrCallArgAccess access) {
    switch (access) {
        case XR_CALL_ARG_PLAIN:
            return "plain";
        case XR_CALL_ARG_REF:
            return "ref";
        case XR_CALL_ARG_MOVE:
            return "move";
        default:
            return "invalid";
    }
}

#endif /* XR_PARAM_MODE_H */
