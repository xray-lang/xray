/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xparse_fix.h - The change of a text that takes a syntax mistake back
 */
#ifndef XPARSE_FIX_H
#define XPARSE_FIX_H

/* A mistake has one only when a single change is certain to be the right one. */
typedef struct XrParseFix {
    char title[96];  /* what the change does */
    char former[32]; /* what stands at the place now, empty for an insertion */
    char text[32];   /* what stands there afterwards */
    int line, column;
} XrParseFix;

#endif  // XPARSE_FIX_H
