/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_point_step.h - Which points of a compilation a test makes fail
 */
#ifndef XIR_POINT_STEP_H
#define XIR_POINT_STEP_H
#include <stddef.h>
/* Each point costs a compilation, and a program that brings in library modules
 * has tens of thousands of points. An odd step then visits about a thousand. */
static inline size_t point_step(size_t count) {return count<=4096 ? 1 : (count/1024)|1;}
#endif
