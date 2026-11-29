/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_loop_reads.h - Map reads that repeat unchanged across a loop
 */
#ifndef XLIR_LOOP_READS_H
#define XLIR_LOOP_READS_H
#include "xlir.h"

/* A read inside a natural loop of values that reach the loop unchanged,
 * through parameters that only ever carry them around, and that nothing
 * inside the loop writes, retires or passes elsewhere. Within one entry of
 * that loop every execution reads the same thing, so a backend may keep what
 * the first execution read until an edge enters the loop again; every such
 * edge leaves a plain or conditional branch.
 *
 * An i64 Map index finds the same entry: the first execution still performs
 * the lookup and its missing-key failure. A held String append reads the
 * same suffix String, named by the value defined before the loop that the
 * suffix carries, and by the String literal that value is, when it is one
 * or a retained copy of one on every path. */
typedef enum XrLirLoopReadKind {
    XR_LIR_LOOP_READ_MAP_INDEX = 1,
    XR_LIR_LOOP_READ_APPEND_SUFFIX
} XrLirLoopReadKind;
typedef struct XrLirLoopReads {
    uint32_t count;       /* reads found */
    uint32_t block_count, loop_count;
    size_t *first;        /* flat offset of each one-based block's instructions */
    uint32_t *read;       /* flat instruction -> read ordinal + 1, or zero */
    uint32_t *loop;       /* read ordinal -> its loop */
    uint8_t *kind;        /* read ordinal -> XrLirLoopReadKind */
    uint32_t *source;     /* read ordinal -> a suffix's value from before the loop */
    uint32_t *literal;    /* read ordinal -> String literal ordinal that value carries, or zero */
    uint32_t *header;     /* loop -> header block */
    uint8_t *inside;      /* loop * (block_count + 1) + block -> in that loop */
} XrLirLoopReads;

/* Analyse one defined function of a verified module. Output starts zeroed;
 * free it with xr_lir_loop_reads_free even after a failure. */
XR_FUNC XrLirStatus xr_lir_loop_reads(const XrLirModule *, XrLirFunction, XrLirLoopReads *);
XR_FUNC void xr_lir_loop_reads_free(XrLirLoopReads *);

/* The read ordinal + 1 at an instruction, or zero. */
static inline uint32_t xr_lir_loop_read(const XrLirLoopReads *reads, uint32_t block, uint32_t ordinal) {
    return reads->read && block && block <= reads->block_count ? reads->read[reads->first[block] + ordinal] : 0;
}
/* Whether the edge from one block to another enters the loop of a read. */
static inline bool xr_lir_loop_read_entry(const XrLirLoopReads *reads, uint32_t read, uint32_t from, uint32_t to) {
    uint32_t loop = reads->loop[read];
    return to == reads->header[loop] && from <= reads->block_count &&
        !reads->inside[(size_t)loop * (reads->block_count + 1) + from];
}
#endif // XLIR_LOOP_READS_H
