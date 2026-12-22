/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_overflow_checks.h - What a build does when an integer operator overflows
 */
#ifndef XR_OVERFLOW_CHECKS_H
#define XR_OVERFLOW_CHECKS_H
#include <stdbool.h>
#include <string.h>

/* The operator wraps in every mode. Report names each overflowing position
 * once on standard error, and panic ends the program at the first one. */
typedef enum XrOverflowChecks {
    XR_OVERFLOW_CHECKS_OFF, XR_OVERFLOW_CHECKS_REPORT, XR_OVERFLOW_CHECKS_PANIC
} XrOverflowChecks;

/* The spelling shared by the command line and the project file. */
static inline bool xr_overflow_checks_parse(const char *text, XrOverflowChecks *output) {
    if (!strcmp(text, "off")) *output = XR_OVERFLOW_CHECKS_OFF;
    else if (!strcmp(text, "report")) *output = XR_OVERFLOW_CHECKS_REPORT;
    else if (!strcmp(text, "panic")) *output = XR_OVERFLOW_CHECKS_PANIC;
    else return false;
    return true;
}
#endif // XR_OVERFLOW_CHECKS_H
